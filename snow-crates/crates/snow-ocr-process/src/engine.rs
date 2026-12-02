use super::{Config, TextDetectionProcessing, acceleration::Context};
use simd_paddle_ocr_rs::{
    builder::OcrModelSet,
    cpu::CpuContext,
    detector::DetResizePolicy,
    error::ErrorKind,
    image::{ImageError, ImageResult, ImageView, PixelFormat},
    model::Model,
    ocr::{OcrRequest, RunOptions},
    recognizer::{Dictionary, RecognitionScoreMode, RecognizerOptions},
    runtime::ExecutionTarget,
};
use snow_memory::RasterBuffer;
use std::{path::Path, sync::Arc, thread};

pub(super) struct InputImage {
    pub width: usize,
    pub height: usize,
    pub pixels: RasterBuffer,
}

impl InputImage {
    pub fn view(&self) -> ImageResult<ImageView<'_>> {
        ImageView::new(
            self.pixels.as_slice(),
            self.width,
            self.height,
            0,
            PixelFormat::Bgr24,
        )
    }
}

#[derive(Debug, PartialEq)]
pub(super) struct OcrLine {
    pub text: String,
    pub score: f32,
    pub points: [[f32; 2]; 4],
}

fn accepted_line(text: &str, score: f32, points: [[f32; 2]; 4]) -> Option<OcrLine> {
    (!text.trim().is_empty() && score.is_finite() && score >= 0.5).then(|| OcrLine {
        text: text.to_owned(),
        score,
        points,
    })
}

fn source_quad(mut points: [[f32; 2]; 4], width: usize, height: usize) -> [[f32; 2]; 4] {
    // The detector's enclosing rotated rectangle can extend beyond a clipped
    // contour. Preserve Snow Shot's source-image bounds at the IPC boundary.
    for point in &mut points {
        point[0] = point[0].clamp(0., width as f32);
        point[1] = point[1].clamp(0., height as f32);
    }
    points
}

pub(super) struct Engine {
    request: OcrRequest,
}

impl Engine {
    pub fn recreate(self) -> ImageResult<Self> {
        let plan = self.request.plan().clone();
        // Drop all mutable storage before creating its replacement.
        drop(self.request);
        Ok(Self {
            request: plan.request()?,
        })
    }

    pub fn uses_gpu(&self) -> bool {
        self.request.uses_gpu()
    }

    pub fn backend(&self) -> &'static str {
        if self.uses_gpu() { "gpu" } else { "cpu" }
    }

    pub fn run(&mut self, input: &InputImage) -> ImageResult<Vec<OcrLine>> {
        // The request owns reusable scratch. Copy only the accepted output before
        // it crosses the completion channel; never copy the input raster again.
        Ok(self
            .request
            .run(input.view()?, RunOptions::default())?
            .iter()
            .filter_map(|line| {
                accepted_line(
                    line.text,
                    line.recognition_score,
                    source_quad(line.detection.points, input.width, input.height),
                )
            })
            .collect())
    }
}

pub(super) fn make_engine(
    config: &Config,
    thread_budget: usize,
    gpu: Option<Arc<Context>>,
) -> ImageResult<Engine> {
    make_engine_for_models(
        &config.detector_model,
        &config.recognizer_model,
        thread_budget,
        config.text_detection_processing,
        gpu,
    )
}

pub(super) fn make_engine_for_models(
    detector: &Path,
    recognizer: &Path,
    thread_budget: usize,
    processing: TextDetectionProcessing,
    gpu: Option<Arc<Context>>,
) -> ImageResult<Engine> {
    make_engine_with_policy(
        detector,
        recognizer,
        thread_budget,
        processing,
        gpu,
        DetResizePolicy::Native,
    )
}

#[cfg(feature = "sizing-validation")]
impl Engine {
    pub(super) fn detector_for_validation(
        &self,
    ) -> ImageResult<simd_paddle_ocr_rs::detector::Detector> {
        let plan = self.request.plan();
        let mut detector = plan.extractor().detector().request()?;
        detector
            .set_execution_context(plan.cpu_context().clone(), plan.cpu_context().capacity())?;
        Ok(detector)
    }

    pub(super) fn detected_on_gpu(&self) -> bool {
        self.request.extractor().detector().uses_gpu()
    }
}

pub(super) fn make_engine_with_policy(
    detector: &Path,
    recognizer: &Path,
    thread_budget: usize,
    processing: TextDetectionProcessing,
    gpu: Option<Arc<Context>>,
    policy: DetResizePolicy,
) -> ImageResult<Engine> {
    let (detection, (recognition, dictionary)) = prepare_pair(
        thread_budget > 1,
        || {
            Model::load_path(detector)
                .map(Arc::new)
                .map_err(|error| ImageError::caused_by(error.kind(), "detection model", error))
        },
        || load_recognition_model(recognizer),
    )?;
    let target = if gpu.is_some() {
        ExecutionTarget::Gpu
    } else {
        ExecutionTarget::Cpu
    };
    let mut builder = OcrModelSet::new(detection, recognition, dictionary, None)
        .builder()
        .cpu_context(Arc::new(CpuContext::new(thread_budget.max(1))?))
        .execution_target(target)
        .detector_resize_policy(policy)
        .direction_classification(false);
    #[cfg(feature = "gpu")]
    if let Some(gpu) = gpu {
        builder = builder.gpu_context(gpu);
    }
    if processing == TextDetectionProcessing::SpeedFirst {
        builder = builder.recognizer_options(RecognizerOptions {
            min_width: 48,
            score_mode: RecognitionScoreMode::Probability,
            ..Default::default()
        });
    }
    Ok(Engine {
        request: builder.build()?.request()?,
    })
}

fn load_recognition_model(path: &Path) -> ImageResult<(Arc<Model>, Arc<Dictionary>)> {
    let (model, characters) = Model::load_path_with_metadata(path, "character")
        .map_err(|error| ImageError::caused_by(error.kind(), "recognition model", error))?;
    let characters = characters.ok_or_else(|| {
        ImageError::with_kind(
            ErrorKind::InvalidInput,
            "recognition model is missing character metadata",
        )
    })?;
    let dictionary = Dictionary::from_utf8(characters.as_bytes()).map_err(|error| {
        ImageError::caused_by(error.kind(), "recognition model character metadata", error)
    })?;
    Ok((Arc::new(model), Arc::new(dictionary)))
}

fn prepare_pair<A: Send, B>(
    parallel: bool,
    first: impl FnOnce() -> ImageResult<A> + Send,
    second: impl FnOnce() -> ImageResult<B>,
) -> ImageResult<(A, B)> {
    if !parallel {
        return Ok((first()?, second()?));
    }
    // One extra loader overlaps both parsing and compilation. Join even on
    // failure: no model allocation or background task escapes preparation.
    thread::scope(|scope| {
        let worker = thread::Builder::new()
            .name("snow-ocr-model".into())
            .spawn_scoped(scope, first)
            .map_err(|error| ImageError::caused_by(ErrorKind::Io, "model loader thread", error))?;
        let second = second();
        let first = worker.join().map_err(|_| {
            ImageError::with_kind(ErrorKind::Execution, "model loader thread panicked")
        })?;
        Ok((first?, second?))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn model_preparation_overlaps_tasks_and_preserves_result_order() {
        let barrier = std::sync::Barrier::new(2);
        assert_eq!(
            prepare_pair(
                true,
                || {
                    barrier.wait();
                    Ok(1)
                },
                || {
                    barrier.wait();
                    Ok(2)
                }
            )
            .unwrap(),
            (1, 2)
        );
        assert_eq!(prepare_pair(false, || Ok(1), || Ok(2)).unwrap(), (1, 2));
    }

    #[test]
    fn model_preparation_joins_and_drops_successful_peer_on_failure() {
        struct ModelResource(Arc<std::sync::atomic::AtomicBool>);
        impl Drop for ModelResource {
            fn drop(&mut self) {
                self.0.store(true, std::sync::atomic::Ordering::Release);
            }
        }
        for fail_first in [false, true] {
            let dropped = Arc::new(std::sync::atomic::AtomicBool::new(false));
            let load = |fail| {
                if fail {
                    Err(ImageError::new("invalid model"))
                } else {
                    Ok(ModelResource(dropped.clone()))
                }
            };
            assert!(prepare_pair(true, || load(fail_first), || load(!fail_first)).is_err());
            assert!(dropped.load(std::sync::atomic::Ordering::Acquire));
        }
    }

    #[test]
    fn result_filter_keeps_geometry_and_owned_utf8_text() {
        let points = [[1., 2.], [3., 2.], [3., 4.], [1., 4.]];
        let mut text = String::from("文字 Snow");
        let line = accepted_line(&text, 0.5, points).unwrap();
        text.clear();
        assert_eq!(line.text, "文字 Snow");
        assert_eq!(line.points, points);
        assert!(accepted_line(" ", 1., points).is_none());
        assert!(accepted_line("text", 0.499, points).is_none());
        assert!(accepted_line("text", f32::NAN, points).is_none());
    }

    #[test]
    fn enclosing_quad_is_clipped_in_original_image_coordinates() {
        let quad = [[5., 4.], [133.72, 13.05], [130., 66.], [-1.28, 73.]];
        assert_eq!(
            source_quad(quad, 130, 70),
            [[5., 4.], [130., 13.05], [130., 66.], [0., 70.]]
        );
    }
}
