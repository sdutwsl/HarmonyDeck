#ifndef HD_GLIBC_BROKER_H
#define HD_GLIBC_BROKER_H

#include <AbilityKit/native_child_process.h>
#include <string>

Ability_NativeChildProcess_ErrCode hd_start_glibc(std::string &specPath, int32_t &pid);
Ability_NativeChildProcess_ErrCode hd_start_virgl(const std::string &filesDir, int32_t &pid);
Ability_NativeChildProcess_ErrCode hd_start_proton_probe(const std::string &filesDir, const std::string &exePath,
                                                         int32_t &pid);
int hd_start_exec_broker(const std::string &filesDir);
bool hd_glibc_running(int32_t pid);
void hd_stop_exec_broker();

#endif
