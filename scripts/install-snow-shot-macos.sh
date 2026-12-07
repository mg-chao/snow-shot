#!/bin/bash
# Standalone installer. Keep compatible with Apple's Bash 3.2 and system tools.
set -Eeuo pipefail

# Public certificate pin, shared with the publisher. Never re-sign on user machines.
PROJECT_SIGNING_CERTIFICATE_SHA1='A531FC00F5E11AC6AD38E5923401313F45A7CEAD'

edition=full
product_name="Snow Shot"
product_slug=snow-shot
product_executable=snow_shot
product_bundle_id=com.snowshot.snow_shot
language=auto
launch=1
local_dmg=''
prepare_app=''
repair=0
prepare_owned=0
prepare_committed=0
work=''
mount_dir=''
package_mounted=0
mounted_device=''
slot=''
state=''
lock_owned=0
committed=0
replacement_started=0
had_previous=0
needs_sudo=0
destination='/Applications/Snow Shot.app'
previous_destination=''
github_pid=''
gitee_pid=''
metadata_pid=''

message() {
    local en cn tw
    case "$1" in
        usage) en='Usage: install-snow-shot-macos.sh [--edition full|mini] [--lang auto|en|zh-CN|zh-TW] [--no-launch] [--dmg PATH] [--prepare-app PATH] [--repair] [--help]'; cn='用法：install-snow-shot-macos.sh [--edition full|mini] [--lang auto|en|zh-CN|zh-TW] [--no-launch] [--dmg 路径] [--prepare-app 路径] [--repair] [--help]'; tw='用法：install-snow-shot-macos.sh [--edition full|mini] [--lang auto|en|zh-CN|zh-TW] [--no-launch] [--dmg 路徑] [--prepare-app 路徑] [--repair] [--help]' ;;
        help) en='Downloads, verifies, and installs the project-signed Snow Shot app without changing its signature. --dmg requires PATH.sha256. --prepare-app requires --dmg and a fresh absolute .app path; it stages the app without installing or launching. --no-launch skips launching. --repair verifies the installed project-signed app and removes download quarantine without replacing or re-signing it. --lang overrides automatic language selection. First installation or migration requires macOS privacy authorization.'; cn='下载、验证并安装项目统一签名的 Snow Shot，不修改应用签名。--dmg 需要对应的 PATH.sha256 文件。--prepare-app 需要 --dmg 和尚不存在的绝对 .app 路径；仅暂存应用，不安装或启动。--no-launch 跳过启动。--repair 验证已安装的项目签名应用并清除下载隔离标记，不替换或重签应用。--lang 指定界面语言。首次安装或迁移需要授予 macOS 隐私权限。'; tw='下載、驗證並安裝專案統一簽署的 Snow Shot，不修改應用程式簽章。--dmg 需要對應的 PATH.sha256 檔案。--prepare-app 需要 --dmg 和尚不存在的絕對 .app 路徑；僅暫存應用程式，不安裝或啟動。--no-launch 跳過啟動。--repair 驗證已安裝的專案簽署應用程式並清除下載隔離標記，不取代或重新簽署應用程式。--lang 指定介面語言。首次安裝或移轉需要授予 macOS 隱私權限。' ;;
        arguments) en='Invalid or incomplete option. Run with --help.'; cn='选项无效或不完整。请使用 --help 查看帮助。'; tw='選項無效或不完整。請使用 --help 查看說明。' ;;
        platform) en='Snow Shot requires macOS 15 or later on Apple Silicon or Intel.'; cn='Snow Shot 需要运行 macOS 15 或更新版本的 Apple Silicon 或 Intel Mac。'; tw='Snow Shot 需要執行 macOS 15 或更新版本的 Apple Silicon 或 Intel Mac。' ;;
        root) en='Run this script as your desktop user, without sudo. Administrator access is requested only when needed.'; cn='请以当前桌面用户运行脚本，不要直接使用 root。仅在需要时请求管理员权限。'; tw='請以目前桌面使用者執行指令碼，不要直接使用 root。僅在需要時請求管理員權限。' ;;
        primary) en='[1/5] Downloading the latest macOS package…'; cn='[1/5] 正在下载最新 macOS 安装包…'; tw='[1/5] 正在下載最新 macOS 安裝套件…' ;;
        fallback) en='Selected download unavailable or invalid; trying the same release on the other channel…'; cn='所选下载源不可用或验证失败，正在从另一渠道获取相同版本…'; tw='所選下載來源無法使用或驗證失敗，正在從另一管道取得相同版本…' ;;
        unavailable) en='No valid package is available from GitHub or Gitee. Retry later; the installed app has not changed.'; cn='GitHub 和 Gitee 均无有效安装包。请稍后重试；已安装的应用未被更改。'; tw='GitHub 和 Gitee 均無有效安裝套件。請稍後重試；已安裝的應用程式未被變更。' ;;
        verify) en='[2/5] Verifying the package and application…'; cn='[2/5] 正在验证安装包和应用…'; tw='[2/5] 正在驗證安裝套件與應用程式…' ;;
        invalid) en='Package validation failed. Download the matching macOS DMG and its .sha256 file again.'; cn='安装包验证失败。请重新下载匹配的 macOS DMG 及其 .sha256 文件。'; tw='安裝套件驗證失敗。請重新下載相符的 macOS DMG 及其 .sha256 檔案。' ;;
        signing) en='[3/5] Verifying the project signing identity…'; cn='[3/5] 正在验证项目签名身份…'; tw='[3/5] 正在驗證專案簽署身分…' ;;
        continuity) en='The app does not match the Snow Shot project signing identity. Installation stopped. Download a current release and its matching installer; do not re-sign the app.'; cn='应用不符合 Snow Shot 项目签名身份。安装已停止。请下载当前发布版本及其配套安装脚本，不要重新签名应用。'; tw='應用程式不符合 Snow Shot 專案簽署身分。安裝已停止。請下載目前發行版本及其配套安裝指令碼，請勿重新簽署應用程式。' ;;
        install) en='[4/5] Installing into /Applications…'; cn='[4/5] 正在安装到 /Applications…'; tw='[4/5] 正在安裝到 /Applications…' ;;
        sudo) en='Administrator access is needed to replace the application. Enter your Mac login password if prompted.'; cn='替换应用需要管理员权限。如有提示，请输入 Mac 登录密码。'; tw='取代應用程式需要管理員權限。如有提示，請輸入 Mac 登入密碼。' ;;
        quit) en='Closing the installed Snow Shot…'; cn='正在关闭已安装的 Snow Shot…'; tw='正在關閉已安裝的 Snow Shot…' ;;
        running) en='Snow Shot did not quit. Finish any recording, quit the app manually, and run the installer again.'; cn='Snow Shot 未退出。请结束录制并手动退出应用，然后重新运行安装器。'; tw='Snow Shot 未結束。請結束錄製並手動結束應用程式，然後重新執行安裝程式。' ;;
        done) en='[5/5] Snow Shot is installed.'; cn='[5/5] Snow Shot 安装完成。'; tw='[5/5] Snow Shot 安裝完成。' ;;
        permissions) en='On first installation or migration from ad-hoc or local signing, grant Screen Recording and Accessibility in System Settings when requested. Current DMG, installer, and Homebrew releases share one project identity. Use an updated installer. Permission retention still depends on macOS consent policy.'; cn='首次安装或从临时、本地签名迁移时，请按提示在系统设置中授予屏幕录制和辅助功能权限。当前 DMG、安装脚本和 Homebrew 发布版本使用同一项目身份。请使用更新后的安装脚本。权限保留仍受 macOS 授权策略控制。'; tw='首次安裝或從臨時、本機簽署移轉時，請依提示在系統設定中授予螢幕錄製和輔助使用權限。目前 DMG、安裝指令碼和 Homebrew 發行版本使用同一專案身分。請使用更新後的安裝指令碼。權限保留仍受 macOS 授權政策控制。' ;;
        failed) en='Installation failed. Check the diagnostic below, resolve the issue, and retry.'; cn='安装失败。请检查下方诊断信息，解决问题后重试。'; tw='安裝失敗。請檢查下方診斷資訊，解決問題後重試。' ;;
        rollback) en='Restoring the previous application…'; cn='正在恢复原应用…'; tw='正在還原原應用程式…' ;;
        recovery) en='Automatic cleanup or recovery failed. Keep the following directory; it may contain your previous app. Restore previous.app to the installation path printed below before retrying:'; cn='自动清理或恢复失败。请保留以下目录，其中可能包含原应用。重试前请将 previous.app 恢复到下方显示的安装路径：'; tw='自動清理或還原失敗。請保留以下目錄，其中可能包含原應用程式。重試前請將 previous.app 還原至下方顯示的安裝路徑：' ;;
        eject_failed) en='Installation stopped because the installer disk image could not be ejected.'; cn='无法推出安装镜像，安装已停止。'; tw='無法退出安裝映像檔，安裝已停止。' ;;
        detach) en='If the installer disk image is still attached, eject it from Terminal:'; cn='如果安装镜像仍处于挂载状态，请在终端中推出：'; tw='如果安裝映像檔仍處於掛載狀態，請在終端機中退出：' ;;
        state) en='Installer state is unsafe or another installation is running. Check ownership and symlinks in the directory below. Remove its lock directory only after confirming no installer is running:'; cn='安装器状态不安全或已有安装正在运行。请检查下方目录的所有权及符号链接。仅在确认没有安装器运行后移除 lock 目录：'; tw='安裝程式狀態不安全或已有安裝正在執行。請檢查下方目錄的擁有權及符號連結。僅在確認沒有安裝程式執行後移除 lock 目錄：' ;;
        launch) en='Installed successfully, but launch failed. Open Snow Shot from Applications in Finder.'; cn='安装成功，但启动失败。请从访达的“应用程序”打开 Snow Shot。'; tw='安裝成功，但啟動失敗。請從 Finder 的「應用程式」開啟 Snow Shot。' ;;
        repairing) en='[1/2] Verifying the installed application…'; cn='[1/2] 正在验证已安装的应用…'; tw='[1/2] 正在驗證已安裝的應用程式…' ;;
        not_installed) en='Snow Shot is not installed in /Applications. Run the installer without --repair to install it.'; cn='/Applications 中未安装 Snow Shot。请在不带 --repair 的情况下运行安装器进行安装。'; tw='/Applications 中未安裝 Snow Shot。請在不帶 --repair 的情況下執行安裝程式進行安裝。' ;;
        repaired) en='[2/2] The installed application is verified. Download quarantine metadata has been removed.'; cn='[2/2] 已安装应用验证完成，下载隔离标记已清除。'; tw='[2/2] 已安裝應用程式驗證完成，下載隔離標記已清除。' ;;
        signature_preserved) en='The application signature was not changed. Existing macOS privacy grants can remain attached to this identity.'; cn='应用签名未改变，现有 macOS 隐私授权可以继续绑定到该签名身份。'; tw='應用程式簽章未變更，現有 macOS 隱私授權可以繼續綁定到該簽署身分。' ;;
        *) return 1 ;;
    esac
    case "$language" in zh-CN) printf '%s\n' "${cn//Snow Shot/$product_name}" ;; zh-TW) printf '%s\n' "${tw//Snow Shot/$product_name}" ;; *) printf '%s\n' "${en//Snow Shot/$product_name}" ;; esac
}

say() {
    if [[ -t 1 && -z "${NO_COLOR:-}" ]]; then printf '\033[1;36m'; fi
    message "$1"
    if [[ -t 1 && -z "${NO_COLOR:-}" ]]; then printf '\033[0m'; fi
}

die() { message "$1" >&2; exit 1; }
run() { "$@" >> "$work/diagnostic.log" 2>&1; }
as_install() {
    if [[ "$needs_sudo" == 1 ]]; then sudo -- "$@"; else "$@"; fi
}

select_language() {
    [[ "$language" == auto ]] || return 0
    local preference="${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}"
    if [[ -z "$preference" || "$preference" == C || "$preference" == POSIX || "$preference" == en_US.UTF-8 ]]; then
        preference=$(defaults read -g AppleLanguages 2>/dev/null | sed -n '2p') || preference=''
    fi
    case "$preference" in
        *zh-TW*|*zh_TW*|*zh-HK*|*zh_HK*|*zh-Hant*) language=zh-TW ;;
        *zh*) language=zh-CN ;;
        *) language=en ;;
    esac
}

version_supported() {
    awk -v actual="$1" -v required="$2" 'BEGIN {
        if (actual !~ /^[0-9]+(\.[0-9]+)*$/ || required !~ /^[0-9]+(\.[0-9]+)*$/) exit 1;
        split(actual,a,"."); split(required,b,".");
        for(i=1;i<=3;i++) { if(a[i]+0>b[i]+0) exit 0; if(a[i]+0<b[i]+0) exit 1; } exit 0;
    }'
}

detect_architecture() {
    local machine
    machine=$(uname -m)
    if [[ "$machine" == arm64 ]] || [[ "$(sysctl -n hw.optional.arm64 2>/dev/null || true)" == 1 ]]; then
        arch=arm64; asset_arch=arm64
    elif [[ "$machine" == x86_64 ]]; then
        arch=x64; asset_arch=x86_64
    else
        return 1
    fi
}

fetch() {
    run curl --fail --silent --show-error --location --proto '=https' --proto-redir '=https' \
        --connect-timeout 15 --max-time 600 --retry 2 --retry-max-time 120 \
        --output "$2" "$1"
}

stop_metadata_request() {
    if [[ -n "$metadata_pid" ]]; then
        kill "$metadata_pid" 2>/dev/null || true
        wait "$metadata_pid" 2>/dev/null || true
        metadata_pid=''
    fi
}

stop_discovery() {
    local pid
    for pid in "$github_pid" "$gitee_pid"; do
        [[ -z "$pid" ]] || kill "$pid" 2>/dev/null || true
    done
    for pid in "$github_pid" "$gitee_pid"; do
        [[ -z "$pid" ]] || wait "$pid" 2>/dev/null || true
    done
    github_pid=''; gitee_pid=''
}

fetch_metadata() {
    local status=0
    # Wait on an asynchronous curl so discovery's signal trap can interrupt it.
    curl --fail --silent --show-error --location --proto '=https' --proto-redir '=https' \
        --connect-timeout 10 --max-time 30 --max-filesize 8388608 --output "$2" "$1" \
        >> "$work/diagnostic.log" 2>&1 &
    metadata_pid=$!
    wait "$metadata_pid" || status=$?
    metadata_pid=''
    return "$status"
}

verify_checksum() {
    local expected actual
    [[ -f "$1" && -f "$2" ]] || return 1
    expected=$(awk 'NF { count++; if (count==1) value=$1 } END { if(count!=1) exit 1; print value }' "$2") || return 1
    [[ "$expected" =~ ^[[:xdigit:]]{64}$ ]] || return 1
    actual=$(shasum -a 256 "$1") || return 1
    [[ "$(printf '%s' "$expected" | tr '[:upper:]' '[:lower:]')" == "${actual%% *}" ]]
}

# JXA uses system Foundation for JSON; no Python, jq, or developer tools needed.
release_urls() {
    osascript -l JavaScript - "$1" "$asset_arch" "$2" "${3:-}" "${4:-}" "$product_slug" <<'JXA'
ObjC.import('Foundation');
function run(argv) {
    const data = $.NSData.dataWithContentsOfFile(argv[0]);
    if (!data) throw Error('Missing release metadata');
    const json = ObjC.unwrap($.NSString.alloc.initWithDataEncoding(data, $.NSUTF8StringEncoding));
    const releases = JSON.parse(json);
    if (!Array.isArray(releases)) throw Error('Expected release list');
    const tagPattern = /^v(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?_snow-shot$/;
    function valid(match) {
        if (!match) return false;
        return !match[4] || match[4].split('.').every(id => !/^\d+$/.test(id) || id === '0' || id[0] !== '0');
    }
    function compareNumeric(a, b) {
        if (a.length !== b.length) return a.length < b.length ? -1 : 1;
        return a < b ? -1 : a > b ? 1 : 0;
    }
    function compare(a, b) {
        for (let i = 1; i <= 3; i++) {
            const difference = compareNumeric(a[i], b[i]);
            if (difference) return difference;
        }
        if (!a[4] && b[4]) return 1;
        if (a[4] && !b[4]) return -1;
        const left = a[4] ? a[4].split('.') : [];
        const right = b[4] ? b[4].split('.') : [];
        for (let i = 0; i < Math.min(left.length, right.length); i++) {
            const ln = /^\d+$/.test(left[i]);
            const rn = /^\d+$/.test(right[i]);
            if (ln !== rn) return ln ? -1 : 1;
            const difference = ln ? compareNumeric(left[i], right[i]) :
                (left[i] < right[i] ? -1 : left[i] > right[i] ? 1 : 0);
            if (difference) return difference;
        }
        return left.length < right.length ? -1 : left.length > right.length ? 1 : 0;
    }
    let best = null;
    const candidates = [];
    for (const release of releases) {
        if (release.draft) continue;
        const tag = typeof release.tag_name === 'string' && tagPattern.exec(release.tag_name);
        if (!valid(tag) || (argv[3] && release.tag_name !== argv[3])) continue;
        if (argv[2] === 'gitee-list') {
            if (Number.isSafeInteger(release.id) && release.id > 0)
                candidates.push({tag: tag, releaseTag: release.tag_name, id: release.id});
            continue;
        }
        let assets = release.assets;
        if (argv[2] === 'gitee') {
            const attachmentData = $.NSData.dataWithContentsOfFile(argv[4]);
            if (!attachmentData) continue;
            assets = JSON.parse(ObjC.unwrap($.NSString.alloc.initWithDataEncoding(attachmentData, $.NSUTF8StringEncoding)));
        }
        if (!Array.isArray(assets) || assets.length >= 100) continue;
        const version = release.tag_name.slice(1, -'_snow-shot'.length);
        const name = (argv[5] || 'snow-shot') + '-' + version + '-macos-' + argv[1] + '.dmg';
        const image = assets.filter(a => a.name === name);
        const sum = assets.filter(a => a.name === name + '.sha256');
        if (image.length !== 1 || sum.length !== 1) continue;
        const repository = argv[2] === 'github' ? 'https://github.com/mg-chao/snow-shot' :
            'https://gitee.com/mg-chao/snow-apps';
        const prefix = repository + '/releases/download/' + release.tag_name + '/';
        if (image[0].browser_download_url !== prefix + name || sum[0].browser_download_url !== prefix + name + '.sha256') continue;
        if (!best || compare(tag, best.tag) > 0) best = {tag: tag, version: version, image: image[0], sum: sum[0], releaseTag: release.tag_name};
    }
    if (argv[2] === 'gitee-list') {
        candidates.sort((a, b) => compare(b.tag, a.tag));
        if (!candidates.length) throw Error('No Gitee release candidates');
        return candidates.map(candidate => candidate.releaseTag + ' ' + candidate.id).join('\n');
    }
    if (!best) throw Error('No valid release');
    return [best.releaseTag, best.image.browser_download_url, best.sum.browser_download_url].join('\n');
}
JXA
}

release_page_count() {
    osascript -l JavaScript - "$1" <<'JXA'
ObjC.import('Foundation');
function run(argv) {
    const data = $.NSData.dataWithContentsOfFile(argv[0]);
    if (!data) throw Error('Missing release page');
    const releases = JSON.parse(ObjC.unwrap($.NSString.alloc.initWithDataEncoding(data, $.NSUTF8StringEncoding)));
    if (!Array.isArray(releases) || releases.length > 100) throw Error('Invalid release page');
    return String(releases.length);
}
JXA
}

merge_release_pages() {
    osascript -l JavaScript - "$@" <<'JXA'
ObjC.import('Foundation');
function run(argv) {
    let releases = [];
    for (const path of argv) {
        const data = $.NSData.dataWithContentsOfFile(path);
        if (!data) throw Error('Missing release page');
        const page = JSON.parse(ObjC.unwrap($.NSString.alloc.initWithDataEncoding(data, $.NSUTF8StringEncoding)));
        if (!Array.isArray(page) || page.length > 100) throw Error('Invalid release page');
        releases = releases.concat(page);
    }
    return JSON.stringify(releases);
}
JXA
}

discover_channel() {
    trap stop_metadata_request EXIT
    trap 'exit 143' TERM INT HUP
    local channel="$1" base="$2" result candidates tag id page count file
    local -a pages=()
    for page in {1..10}; do
        file="$work/$channel-page-$page.json"
        if ! fetch_metadata "$base?per_page=100&page=$page" "$file"; then break; fi
        pages+=("$file")
        count=$(release_page_count "$file" 2>> "$work/diagnostic.log") || break
        [[ "$count" == 100 ]] || break
    done
    if [[ "${#pages[@]}" == 0 || -z "${count:-}" || "$count" == 100 ]] ||
       ! merge_release_pages "${pages[@]}" > "$work/$channel-releases.json" 2>> "$work/diagnostic.log"; then
        printf 'failed\n' > "$work/$channel-status.tmp"
        mv "$work/$channel-status.tmp" "$work/$channel-status"
        return
    fi
    if [[ "$channel" == github ]]; then
        result=$(release_urls "$work/github-releases.json" github 2>> "$work/diagnostic.log") || result=''
    else
        candidates=$(release_urls "$work/gitee-releases.json" gitee-list 2>> "$work/diagnostic.log") || candidates=''
        result=''
        while read -r tag id; do
            [[ -n "$tag" && "$id" =~ ^[0-9]+$ ]] || continue
            fetch_metadata "https://gitee.com/api/v5/repos/mg-chao/snow-apps/releases/$id/attach_files?per_page=100" \
                "$work/gitee-attachments.json" || continue
            result=$(release_urls "$work/gitee-releases.json" gitee "$tag" \
                "$work/gitee-attachments.json" 2>> "$work/diagnostic.log") && break
        done <<< "$candidates"
    fi
    if [[ -n "$result" ]]; then
        printf '%s\n' "$result" > "$work/$channel-result"
        printf 'ok\n' > "$work/$channel-status.tmp"
    else
        printf 'failed\n' > "$work/$channel-status.tmp"
    fi
    mv "$work/$channel-status.tmp" "$work/$channel-status"
}

discover_release() {
    local channel
    discover_channel github 'https://api.github.com/repos/mg-chao/snow-shot/releases' &
    github_pid=$!
    discover_channel gitee 'https://gitee.com/api/v5/repos/mg-chao/snow-apps/releases' &
    gitee_pid=$!
    while :; do
        for channel in github gitee; do
            [[ -f "$work/$channel-status" && ! -f "$work/$channel-checked" ]] || continue
            : > "$work/$channel-checked"
            if [[ "$(cat "$work/$channel-status")" == ok ]]; then
                selected_channel="$channel"
                selected_urls=$(cat "$work/$channel-result")
                return 0
            fi
        done
        [[ -f "$work/github-checked" && -f "$work/gitee-checked" ]] && return 1
        sleep 0.1
    done
}

download_selected_package() {
    local urls="$1" rest dmg_url sum_url
    rest=${urls#*$'\n'}
    [[ "$rest" != "$urls" ]] || return 1
    dmg_url=${rest%%$'\n'*}
    sum_url=${rest#*$'\n'}
    [[ "$sum_url" != "$rest" && "$sum_url" != *$'\n'* ]] || return 1
    fetch "$dmg_url" "$work/package.dmg" && fetch "$sum_url" "$work/package.dmg.sha256" || return 1
    say verify
    validate_and_stage "$work/package.dmg" "$work/package.dmg.sha256"
}

mount_package() {
    local dmg="$1" help status=0
    : > "$work/attach.log" || return 1
    mount_dir="$work/volume"
    mkdir -p "$mount_dir" || return 1
    help=$(diskutil image attach --help 2>/dev/null) || help=''
    # Capture the device list separately so cleanup can read it even after an interrupt.
    if [[ "$help" == *--mountPoint* && "$help" == *--mountOptions* ]]; then
        diskutil image attach --readOnly --mountOptions nobrowse --mountPoint "$mount_dir" "$dmg" \
            > "$work/attach.log" 2>> "$work/diagnostic.log" || status=$?
    else
        hdiutil attach -readonly -nobrowse -noautoopen -mountpoint "$mount_dir" "$dmg" \
            > "$work/attach.log" 2>> "$work/diagnostic.log" || status=$?
    fi
    if [[ "$status" == 0 ]]; then package_mounted=1; fi
    cat "$work/attach.log" >> "$work/diagnostic.log"
    return "$status"
}

unmount_package() {
    [[ -n "$mount_dir" ]] || return 0
    local attempt
    if [[ -s "$work/attach.log" ]]; then
        # The whole disk precedes its partitions and survives a partial unmount.
        mounted_device=$(awk '$1 ~ /^\/dev\/disk[0-9]+$/ { print $1; exit }' "$work/attach.log") || return 1
    fi
    if [[ -n "$mounted_device" || "$package_mounted" == 1 ]]; then
        for attempt in 1 2 3; do
            if run diskutil eject "${mounted_device:-$mount_dir}"; then break; fi
            [[ "$attempt" != 3 ]] || return 1
            sleep 1
        done
    fi
    package_mounted=0
    mounted_device=''
    mount_dir=''
}

validate_and_stage() {
    local dmg="$1" sum="$2" bundle minimum executable description
    verify_checksum "$dmg" "$sum" || return 1
    run hdiutil verify "$dmg" || return 1
    mount_package "$dmg" || return 1
    bundle="$mount_dir/$product_name.app"
    if [[ ! -e "$bundle" ]]; then bundle="$mount_dir/$product_executable.app"; fi
    [[ -d "$bundle" && ! -L "$bundle" ]] || return 1
    [[ "$(plutil -extract CFBundleIdentifier raw -o - "$bundle/Contents/Info.plist" 2>> "$work/diagnostic.log")" == "$product_bundle_id" ]] || return 1
    executable=$(plutil -extract CFBundleExecutable raw -o - "$bundle/Contents/Info.plist" 2>> "$work/diagnostic.log") || return 1
    [[ "$executable" == "$product_executable" && -x "$bundle/Contents/MacOS/$executable" ]] || return 1
    minimum=$(plutil -extract LSMinimumSystemVersion raw -o - "$bundle/Contents/Info.plist" 2>> "$work/diagnostic.log") || return 1
    version_supported "$os_version" "$minimum" || return 1
    description=$(file -b "$bundle/Contents/MacOS/$executable") || return 1
    [[ "$description" == *Mach-O* && "$description" == *"$asset_arch"* ]] || return 1
    verify_project_application "$bundle" || return 1
    run ditto "$bundle" "$work/$product_executable.app" || return 1
    verify_project_application "$work/$product_executable.app" || return 1
    unmount_package || die eject_failed
}

obtain_package() {
    local other tag urls candidate id
    if [[ -n "$local_dmg" ]]; then
        say verify
        validate_and_stage "$local_dmg" "$local_dmg.sha256" || die invalid
        return
    fi
    say primary
    discover_release || die unavailable
    if download_selected_package "$selected_urls"; then
        stop_discovery
        return
    fi
    unmount_package || die eject_failed
    rm -rf -- "$work/$product_executable.app"
    say fallback
    tag=${selected_urls%%$'\n'*}
    other=github
    [[ "$selected_channel" == github ]] && other=gitee
    if [[ "$other" == github ]]; then wait "$github_pid" 2>/dev/null || true
    else wait "$gitee_pid" 2>/dev/null || true; fi
    [[ "$(cat "$work/$other-status" 2>/dev/null)" == ok ]] || die unavailable
    if [[ "$other" == gitee ]]; then
        candidate=$(release_urls "$work/gitee-releases.json" gitee-list "$tag" 2>> "$work/diagnostic.log") || die unavailable
        id=${candidate#* }
        [[ "$id" =~ ^[0-9]+$ ]] || die unavailable
        fetch_metadata "https://gitee.com/api/v5/repos/mg-chao/snow-apps/releases/$id/attach_files?per_page=100" \
            "$work/gitee-attachments.json" || die unavailable
        urls=$(release_urls "$work/gitee-releases.json" gitee "$tag" \
            "$work/gitee-attachments.json" 2>> "$work/diagnostic.log") || die unavailable
    else
        urls=$(release_urls "$work/github-releases.json" github "$tag" 2>> "$work/diagnostic.log") || die unavailable
    fi
    download_selected_package "$urls" || die unavailable
    stop_discovery
}

prepare_state() {
    state="$HOME/Library/Application Support/$product_name/Installer"
    # Check every existing ancestor before creating anything beneath it.
    local part="$HOME" component
    for component in Library 'Application Support' "$product_name" Installer; do
        part="$part/$component"
        [[ ! -L "$part" && ( ! -e "$part" || ( -d "$part" && "$(stat -f %u "$part")" == "$(id -u)" ) ) ]] || { message state >&2; printf '%s\n' "$part" >&2; exit 1; }
    done
    mkdir -p "$state"
    chmod 700 "$state"
    mkdir "$state/lock" 2>/dev/null || { message state >&2; printf '%s\n' "$state" >&2; exit 1; }
    lock_owned=1
}

project_requirement() {
    [[ "$PROJECT_SIGNING_CERTIFICATE_SHA1" =~ ^[A-F0-9]{40}$ ]] || return 1
    printf 'identifier "%s" and anchor H"%s"\n' "$product_bundle_id" "$PROJECT_SIGNING_CERTIFICATE_SHA1"
}

verify_project_application() {
    local bundle="$1" expected dr
    expected=$(project_requirement) || return 1
    run codesign --verify --deep --strict "$bundle" || return 1
    run codesign --verify --strict -R "=$expected" "$bundle" || return 1
    dr=$(codesign -d -r- "$bundle" 2>> "$work/diagnostic.log" | sed -n 's/^# //; s/^designated => //p') || return 1
    [[ -n "$dr" && "$dr" != *cdhash* ]]
}

prepare_project_application() {
    say signing
    verify_project_application "$work/$product_executable.app" || die continuity
    # Keep every sealed byte, including the main executable and nested helpers.
    # Quarantine is transport metadata, outside the application's code identity.
    if xattr -p com.apple.quarantine "$work/$product_executable.app" >/dev/null 2>&1; then
        run xattr -dr com.apple.quarantine "$work/$product_executable.app"
    fi
}

repair_application() {
    local attributes quarantine_line_end=$': com.apple.quarantine\n'
    [[ -d "$destination" && ! -L "$destination" ]] || die not_installed
    say repairing
    verify_project_application "$destination" || die continuity
    # Repair only transport metadata. The project signature and every sealed byte
    # stay intact so macOS can keep existing privacy grants on this identity.
    # Quarantine can be present on a descendant even when the bundle root is clear.
    attributes=$(xattr -rsv "$destination" 2>> "$work/diagnostic.log") || return 1
    if [[ "$attributes"$'\n' == *"$quarantine_line_end"* ]]; then
        if [[ ! -w "$destination" ]]; then
            needs_sudo=1
            say sudo
            sudo -v || return 1
        fi
        run as_install xattr -drs com.apple.quarantine "$destination" || return 1
        attributes=$(xattr -rsv "$destination" 2>> "$work/diagnostic.log") || return 1
        [[ "$attributes"$'\n' != *"$quarantine_line_end"* ]] || return 1
    fi
    committed=1
    say repaired
    say signature_preserved
    if [[ "$launch" == 1 ]]; then run open "$destination" || { message launch >&2; return 1; }; fi
}

installed_pids() {
    pgrep -f "^/Applications/($product_name|$product_executable)[.]app/Contents/MacOS/$product_executable( |$)" || [[ $? == 1 ]]
}

quit_installed() {
    local pids attempt
    pids=$(installed_pids)
    [[ -n "$pids" ]] || return 0
    say quit
    # NSRunningApplication requests normal termination without Finder automation.
    osascript -l JavaScript - "$pids" >> "$work/diagnostic.log" 2>&1 <<'JXA' || die running
ObjC.import('AppKit');
function run(argv) {
    argv[0].split(/\s+/).filter(Boolean).forEach(pid => {
        const app = $.NSRunningApplication.runningApplicationWithProcessIdentifier(Number(pid));
        if (app) app.terminate;
    });
}
JXA
    for ((attempt=0; attempt<20; attempt++)); do
        [[ -n "$(installed_pids)" ]] || return 0
        sleep 1
    done
    die running
}

# Homebrew owns the final app move and uninstall. Reserve only a fresh staging
# directory so cleanup can never remove a caller's existing application.
validate_prepare_output() {
    [[ -n "$local_dmg" && "$prepare_app" == /*.app ]] || die arguments
    local parent="${prepare_app%/*}"
    [[ -d "$parent" && ! -L "$parent" && -w "$parent" && ! -e "$prepare_app" && ! -L "$prepare_app" ]] || die invalid
}

prepare_application() {
    validate_prepare_output
    mkdir "$prepare_app"
    prepare_owned=1
    run ditto "$work/$product_executable.app" "$prepare_app"
    verify_project_application "$prepare_app"
    prepare_committed=1
    say permissions
}

install_application() {
    say install
    local applications_dir="${destination%/*}"
    previous_destination="$destination"
    # Move the old bundle into the existing transaction backup so success adopts
    # the product name and failure restores the original installation path.
    if [[ ! -e "$destination" && -e "$applications_dir/$product_executable.app" ]]; then
        previous_destination="$applications_dir/$product_executable.app"
    fi
    [[ -d "$applications_dir" && ! -L "$applications_dir" && ! -L "$destination" && ( ! -e "$destination" || -d "$destination" ) ]] || die invalid
    [[ ! -L "$previous_destination" && ( ! -e "$previous_destination" || -d "$previous_destination" ) ]] || die invalid
    if [[ ! -w "$applications_dir" ]] || [[ -e "$previous_destination" && ! -w "$previous_destination" ]]; then
        needs_sudo=1
        say sudo
        sudo -v
    fi
    slot=$(as_install mktemp -d "$applications_dir/.snow-shot-install.XXXXXX")
    if [[ "$needs_sudo" == 1 ]]; then as_install chown "$(id -u):$(id -g)" "$slot"; fi
    run ditto "$work/$product_executable.app" "$slot/new.app"
    verify_project_application "$slot/new.app"
    quit_installed
    [[ ! -e "$previous_destination" ]] || had_previous=1
    if [[ "$had_previous" == 1 ]]; then as_install mv "$previous_destination" "$slot/previous.app"; fi
    replacement_started=1
    as_install mv "$slot/new.app" "$destination"
    verify_project_application "$destination"
    committed=1
    say done
    say permissions
    if [[ "$launch" == 1 ]]; then run open "$destination" || { message launch >&2; return 1; }; fi
}

cleanup() {
    local status=$? safe_to_remove=1
    trap - EXIT ERR INT TERM HUP
    set +e
    stop_metadata_request
    stop_discovery
    if [[ "$status" != 0 && -n "$work" && -s "$work/diagnostic.log" ]]; then
        tail -n 15 "$work/diagnostic.log" >&2
    fi
    if [[ "$prepare_owned" == 1 && "$prepare_committed" == 0 ]]; then
        rm -rf -- "$prepare_app" || status=1
    fi
    if [[ -n "$slot" && "$committed" == 0 ]]; then
        if [[ -d "$slot/previous.app" ]]; then
            message rollback >&2
            as_install rm -rf -- "$destination" && as_install mv "$slot/previous.app" "$previous_destination" || safe_to_remove=0
        elif [[ "$replacement_started" == 1 && "$had_previous" == 0 && ! -e "$slot/new.app" ]]; then
            as_install rm -rf -- "$destination" || safe_to_remove=0
        fi
    fi
    if [[ -n "$slot" ]]; then
        if [[ "$safe_to_remove" == 1 ]]; then as_install rm -rf -- "$slot" || safe_to_remove=0; fi
        if [[ "$safe_to_remove" == 0 ]]; then message recovery >&2; printf '%s\n' "$previous_destination" >&2; printf '%s\n' "$slot" >&2; status=1; fi
    fi
    if ! unmount_package; then
        message detach >&2
        printf '  diskutil eject %q\n' "${mounted_device:-$mount_dir}" >&2
        status=1
        # Never recursively remove a directory that might still contain a mount.
    elif [[ -n "$work" ]]; then
        rm -rf -- "$work"
    fi
    if [[ "$lock_owned" == 1 ]]; then rmdir "$state/lock"; fi
    exit "$status"
}

main() {
    # Ignore caller-controlled executable search paths, particularly under sudo.
    export PATH=/usr/bin:/bin:/usr/sbin:/sbin
    umask 077
    local help=0 original_args=("$@")
    select_language
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --edition) [[ $# -ge 2 ]] || die arguments; edition="$2"; shift 2 ;;
            --lang) [[ $# -ge 2 ]] || die arguments; language="$2"; shift 2 ;;
            --no-launch) launch=0; shift ;;
            --dmg) [[ $# -ge 2 && -n "$2" ]] || die arguments; local_dmg="$2"; shift 2 ;;
            --prepare-app) [[ $# -ge 2 && -n "$2" ]] || die arguments; prepare_app="$2"; shift 2 ;;
            --repair) repair=1; shift ;;
            --help|-h) help=1; shift ;;
            *) select_language; die arguments ;;
        esac
    done
    case "$language" in auto|en|zh-CN|zh-TW) ;; *) die arguments ;; esac
    case "$edition" in
        full) ;;
        mini) product_name="Snow Shot Mini"; product_slug=snow-shot-mini; product_executable=snow_shot_mini; product_bundle_id=com.snowshot.snow_shot_mini ;;
        *) die arguments ;;
    esac
    destination="/Applications/$product_name.app"
    select_language
    if [[ "$help" == 1 ]]; then message usage; message help; return; fi
    if [[ -n "$prepare_app" ]]; then validate_prepare_output; fi
    if [[ "$repair" == 1 && ( -n "$local_dmg" || -n "$prepare_app" ) ]]; then die arguments; fi
    [[ "$(uname -s)" == Darwin ]] || die platform
    if [[ "$(id -u)" == 0 ]]; then
        [[ -n "${SUDO_USER:-}" && "$SUDO_USER" != root && "$(id -u "$SUDO_USER")" != 0 && "$SUDO_USER" == "$(stat -f %Su /dev/console)" ]] || die root
        # Bash 3.2 treats an empty array as unset under nounset.
        exec sudo -H -u "$SUDO_USER" -- /bin/bash "${BASH_SOURCE[0]}" ${original_args[@]+"${original_args[@]}"}
    fi
    os_version=$(sw_vers -productVersion)
    version_supported "$os_version" 15 || die platform
    detect_architecture || die platform
    [[ "$edition" != mini || "$asset_arch" == arm64 ]] || die platform
    work=$(mktemp -d "${TMPDIR:-/tmp}/snow-shot-installer.XXXXXX")
    trap cleanup EXIT
    trap 'message failed >&2; exit 1' ERR
    trap 'exit 130' INT
    trap 'exit 143' TERM
    trap 'exit 129' HUP
    prepare_state
    if [[ "$repair" == 1 ]]; then
        repair_application
        return
    fi
    obtain_package
    prepare_project_application
    if [[ -n "$prepare_app" ]]; then
        prepare_application
    else
        install_application
    fi
}

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then main "$@"; fi
