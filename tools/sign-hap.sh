#!/usr/bin/env bash
# Sign an unsigned HAP with a HarmonyOS debug profile.
# Run inside the ubuntu-harmony distrobox.
#   tools/sign-hap.sh <unsigned.hap> <signed.hap>
# Environment (signing material is never stored in this repository):
#   HD_SIGN_CERT     certificate chain (.cer)
#   HD_SIGN_PROFILE  provisioning profile (.p7b); its bundle name must match AppScope/app.json5
#   HD_SIGN_STORE    keystore (.p12)
#   HD_SIGN_ALIAS    key alias            [debugKey]
#   HD_STORE_PWD     keystore password
#   HD_KEY_PWD       key password         [$HD_STORE_PWD]
set -euo pipefail
in=$1 out=$2
tools=${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}
jar=$tools/sdk/default/openharmony/toolchains/lib/hap-sign-tool.jar
: "${HD_SIGN_CERT:?}" "${HD_SIGN_PROFILE:?}" "${HD_SIGN_STORE:?}" "${HD_STORE_PWD:?}"
java -jar "$jar" sign-app \
    -mode localSign -signAlg SHA256withECDSA -signCode 1 \
    -keyAlias "${HD_SIGN_ALIAS:-debugKey}" \
    -keystoreFile "$HD_SIGN_STORE" -keystorePwd "$HD_STORE_PWD" -keyPwd "${HD_KEY_PWD:-$HD_STORE_PWD}" \
    -appCertFile "$HD_SIGN_CERT" -profileFile "$HD_SIGN_PROFILE" \
    -inFile "$in" -outFile "$out"
