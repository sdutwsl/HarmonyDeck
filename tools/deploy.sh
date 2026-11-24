#!/usr/bin/env bash
# Build, sign, install and (optionally) launch HarmonyDeck from the host.
#   tools/deploy.sh [--no-start] [--release]
# Uses the ubuntu-harmony distrobox. Signing material comes from
# ~/apps/HW/eztest-harmony.env (keystore) plus HD_SIGN_CERT/HD_SIGN_PROFILE.
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
start=1 mode=debug
for a; do
    case $a in
        --no-start) start=0 ;;
        --release) mode=release ;;
    esac
done
distrobox enter ubuntu-harmony -- bash -lc "
set -euo pipefail
export OHOS_TOOLS_HOME=\$HOME/apps/HW/command-line-tools
export PATH=\$OHOS_TOOLS_HOME/tool/node/bin:\$OHOS_TOOLS_HOME/bin:\$PATH
source \$HOME/apps/HW/eztest-harmony.env
export HD_SIGN_CERT=\${HD_SIGN_CERT:-\$HOME/apps/HW/debug-sign/office-chain.cer}
export HD_SIGN_PROFILE=\${HD_SIGN_PROFILE:-\$HOME/apps/HW/debug-sign/electronDebug.p7b}
export HD_SIGN_STORE=\${HD_SIGN_STORE:-\$OHOS_SIGN_STORE}
export HD_STORE_PWD=\${HD_STORE_PWD:-\$OH_STORE_PWD}
cd '$repo/app'
hvigorw --mode module -p module=entry@default -p product=default -p buildMode=$mode assembleHap --no-daemon 2>&1 | grep -E 'ERROR|error:|BUILD' || true
test -f entry/build/default/outputs/default/entry-default-unsigned.hap
'$repo/tools/sign-hap.sh' entry/build/default/outputs/default/entry-default-unsigned.hap '$repo/out/HarmonyDeck-$mode.hap' 2>&1 | grep -E 'success|ERROR' | tail -1
hdc install -r '$repo/out/HarmonyDeck-$mode.hap' 2>&1 | grep -iE 'success|fail|error' || true
if [ $start = 1 ]; then
    hdc shell 'hilog -r' >/dev/null 2>&1 || true
    hdc shell 'aa force-stop com.huawei.mygo; aa start -a EntryAbility -b com.huawei.mygo'
fi
"
