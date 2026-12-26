#!/usr/bin/env bash
# Control and debug the installed YasminS5 app over adb. No root and no debuggable build needed.
set -euo pipefail
PKG=${YASMIN_PACKAGE:-com.yasmins5.app}
NS=com.kytyps5.android.debug
ADB=${ADB:-adb}

usage() {
    cat <<'T'
usage: tools/yasmin-adb.sh <command>
  status                 version, debug level, output folder
  games                  installed games: title ID, name, path
  level off|basic|perf|gpu|calls|full
  shaders on|off         also dump shaders (needs a level other than off)
  run <TITLE_ID|path>    stop a running game and start this one
  stop                   stop the app
  live "<k=v;k=v>"       change live knobs of the running game, e.g. live "skip=2b3be82b"; live "" clears
  env "<K=V;--flag v>"   variables and options for every start at a debug level; env "" clears
  log                    follow the emulator log
  crash                  Android's crash buffer and the app's last exit reasons
  report [folder]        make a diagnostics zip on the phone and copy it here
  pull [folder]          copy the whole debug folder (live.log, session.txt, zips, shaders)
  mem                    memory use of the app and the free memory of the phone
  profile [seconds]      CPU profile with simpleperf (default 10) into ./yasmin-perf.data
Set ANDROID_SERIAL to choose a device.
T
}

# Quotes one argument for the shell on the phone.
q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }

send() { # cmd [value]
    local line="am broadcast --receiver-foreground -n $PKG/$NS.DebugReceiver --es cmd $(q "$1")"
    [ $# -lt 2 ] || line+=" --es value $(q "$2")"
    local out
    out=$("$ADB" shell "$line" | tr -d '\r')
    case "$out" in
        *'data="'*) out=${out#*data=\"}; printf '%s\n' "${out%\"*}" ;;
        *) printf '%s\n' "$out" >&2; return 1 ;;
    esac
    case "$out" in error:*) return 1 ;; esac
}

folder() { send status | sed -n 's/^folder=//p'; }
pid() { "$ADB" shell pidof "$PKG" | tr -d '\r' || true; }

command=${1:-help}
[ $# -eq 0 ] || shift
case "$command" in
    status | games) send "$command" ;;
    level | shaders) send "$command" "${1:?value missing; see help}" ;;
    live) send live "${1-}" ;;
    env) send env "${1-}" ;;
    run)
        "$ADB" shell am force-stop "$PKG"
        "$ADB" shell "am start -n $PKG/$NS.AdbLaunch --es game $(q "${1:?title ID or path missing}")"
        ;;
    stop) "$ADB" shell am force-stop "$PKG" ;;
    log) "$ADB" logcat -v threadtime -s YasminS5:V YasminDebug:V YasminPkg:V YasminEnv:V YasminPresets:V YasminPerf:V YasminGpu:V AndroidRuntime:E DEBUG:V libc:F ;;
    crash)
        "$ADB" logcat -b crash -d -v threadtime | tail -n 200
        "$ADB" shell dumpsys activity exit-info "$PKG" | head -n 80
        ;;
    report)
        zip=$(send export)
        "$ADB" pull "${zip#zip=}" "${1:-.}"
        ;;
    pull) "$ADB" pull "$(folder)" "${1:-.}" ;;
    mem)
        "$ADB" shell dumpsys meminfo "$PKG" | head -n 45
        "$ADB" shell cat /proc/meminfo | head -n 5
        ;;
    profile)
        p=$(pid)
        [ -n "$p" ] || { echo "the app is not running" >&2; exit 1; }
        "$ADB" shell simpleperf record --app "$PKG" -g --duration "${1:-10}" -o /data/local/tmp/yasmin-perf.data
        "$ADB" pull /data/local/tmp/yasmin-perf.data .
        ;;
    help | -h | --help) usage ;;
    *) usage >&2; exit 2 ;;
esac
