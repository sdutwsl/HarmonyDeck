#!/usr/bin/env bash
# Build, sign, install and (optionally) launch HarmonyDeck from the host.
#   tools/deploy.sh [--no-start] [--release]
# Uses the ubuntu-harmony distrobox (override with HD_DISTROBOX).
# Provide signing material via HD_SIGN_ENV (an env file defining HD_SIGN_CERT,
# HD_SIGN_PROFILE, HD_SIGN_STORE, HD_STORE_PWD) or export those variables directly.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
bundle=$(sed -n 's/.*"bundleName": *"\([^"]*\)".*/\1/p' "$repo/app/AppScope/app.json5")
box=${HD_DISTROBOX:-ubuntu-harmony}
sign_env=${HD_SIGN_ENV:-}
start=1 mode=debug
for a; do
    case $a in
        --no-start) start=0 ;;
        --release) mode=release ;;
    esac
done
distrobox enter "$box" -- bash -lc "
set -euo pipefail
export OHOS_TOOLS_HOME=\${OHOS_TOOLS_HOME:-\$HOME/apps/HW/command-line-tools}
export PATH=\$OHOS_TOOLS_HOME/tool/node/bin:\$OHOS_TOOLS_HOME/bin:\$PATH
if [ -n '${sign_env}' ] && [ -f '${sign_env}' ]; then
    source '${sign_env}'
fi
export HD_SIGN_STORE=\${HD_SIGN_STORE:-\${OHOS_SIGN_STORE:-}}
export HD_STORE_PWD=\${HD_STORE_PWD:-\${OHOS_STORE_PWD:-}}
cd '$repo/app'
hvigorw --mode module -p module=entry@default -p product=default -p buildMode=$mode assembleHap --no-daemon 2>&1 | grep -E 'ERROR|error:|BUILD' || true
test -f entry/build/default/outputs/default/entry-default-unsigned.hap
'$repo/tools/sign-hap.sh' entry/build/default/outputs/default/entry-default-unsigned.hap '$repo/out/HarmonyDeck-$mode.hap' 2>&1 | grep -E 'success|ERROR' | tail -1
hdc install -r '$repo/out/HarmonyDeck-$mode.hap' 2>&1 | grep -iE 'success|fail|error' || true
if [ $start = 1 ]; then
    hdc shell 'hilog -r' >/dev/null 2>&1 || true
    hdc shell 'aa force-stop $bundle; aa start -a EntryAbility -b $bundle'
fi
"
