#ifndef SNOW_SHOT_TESTS_MACOS_RECORDING_MODAL_PROBE_H
#define SNOW_SHOT_TESTS_MACOS_RECORDING_MODAL_PROBE_H

class QWidget;

bool macosRecordingModalAboveControls(QWidget* modal, QWidget* area, QWidget* toolbar);
bool macosFinishRecordingSavePanel(QWidget* area, QWidget* toolbar, bool accept);

#endif
