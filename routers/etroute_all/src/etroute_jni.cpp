#include <jni.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <signal.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "etroute_app.h"

namespace {

bool ToString(JNIEnv *env, jstring value, std::string *out) {
  if (value == nullptr || out == nullptr) {
    return false;
  }
  const char *chars = env->GetStringUTFChars(value, nullptr);
  if (!chars) {
    return false;
  }
  *out = chars;
  env->ReleaseStringUTFChars(value, chars);
  return true;
}

void ThrowIllegalArgument(JNIEnv *env, const char *message) {
  if (!env || !message) {
    return;
  }
  jclass exc = env->FindClass("java/lang/IllegalArgumentException");
  if (exc) {
    env->ThrowNew(exc, message);
    env->DeleteLocalRef(exc);
  }
}

} // namespace

void LogLine(const char *msg) {
  if (!msg) {
    return;
  }
  std::fprintf(stderr, "[etroute_jni] %s\n", msg);
  std::fflush(stderr);
}

void LogArgs(const std::vector<std::string> &args) {
  std::fprintf(stderr, "[etroute_jni] argv size=%zu\n", args.size());
  for (std::size_t i = 0; i < args.size(); ++i) {
    std::fprintf(stderr, "[etroute_jni] argv[%zu]=%s\n", i, args[i].c_str());
  }
  std::fflush(stderr);
}

int GetEnvInt(const char *name, int default_value) {
  if (!name) {
    return default_value;
  }
  const char *value = std::getenv(name);
  if (!value || !*value) {
    return default_value;
  }
  char *end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value) {
    return default_value;
  }
  if (parsed < 0) {
    return 0;
  }
  if (parsed > 3600) {
    return 3600;
  }
  return static_cast<int>(parsed);
}

void SegvHandler(int sig, siginfo_t *info, void *context) {
  (void)context;
  std::fprintf(stderr, "[etroute_jni] caught signal %d addr=%p\n", sig,
               info ? info->si_addr : nullptr);
  void *frames[64];
  int count = ::backtrace(frames, 64);
  if (count > 0) {
    ::backtrace_symbols_fd(frames, count, STDERR_FILENO);
  }
  std::fflush(stderr);
  _Exit(128 + sig);
}

void InstallSegvHandlerIfEnabled() {
  const char *flag = std::getenv("ETROUTE_JNI_BACKTRACE");
  if (!flag || !*flag || std::strcmp(flag, "0") == 0) {
    return;
  }
  struct sigaction sa;
  std::memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = SegvHandler;
  sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
  ::sigemptyset(&sa.sa_mask);
  ::sigaction(SIGSEGV, &sa, nullptr);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xilinx_rapidwright_rwroute_ETRouteNative_routePhysNative(
    JNIEnv *env,
    jclass,
    jstring jdevice,
    jstring jin,
    jstring jout,
    jobjectArray jargs) {
  std::string device;
  std::string in_path;
  std::string out_path;
  if (!ToString(env, jdevice, &device) ||
      !ToString(env, jin, &in_path) ||
      !ToString(env, jout, &out_path)) {
    ThrowIllegalArgument(env, "ETRouteNative.routePhys: null or invalid path argument");
    return -1;
  }

  std::vector<std::string> args;
  args.reserve(8);
  args.push_back("etroute_jni");
  args.push_back("--device");
  args.push_back(device);
  args.push_back("--in");
  args.push_back(in_path);
  args.push_back("--out");
  args.push_back(out_path);

  if (jargs) {
    jsize len = env->GetArrayLength(jargs);
    if (len > 0) {
      args.reserve(static_cast<std::size_t>(args.size() + len));
      for (jsize i = 0; i < len; ++i) {
        jstring arg = static_cast<jstring>(env->GetObjectArrayElement(jargs, i));
        if (!arg) {
          continue;
        }
        std::string arg_value;
        if (ToString(env, arg, &arg_value)) {
          args.push_back(arg_value);
        }
        env->DeleteLocalRef(arg);
      }
    }
  }

  std::vector<char *> argv;
  argv.reserve(args.size());
  for (auto &arg : args) {
    argv.push_back(const_cast<char *>(arg.c_str()));
  }

  InstallSegvHandlerIfEnabled();
  int sleep_sec = GetEnvInt("ETROUTE_JNI_SLEEP_SEC", 0);
  if (sleep_sec > 0) {
    std::fprintf(stderr, "[etroute_jni] sleeping %d sec before ETRouteMain\n", sleep_sec);
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::seconds(sleep_sec));
  }
  LogLine("calling ETRouteMain");
  LogArgs(args);
  int rc = ETRouteMain(static_cast<int>(argv.size()), argv.data());
  std::fprintf(stderr, "[etroute_jni] ETRouteMain rc=%d\n", rc);
  std::fflush(stderr);
  return static_cast<jint>(rc);
}
