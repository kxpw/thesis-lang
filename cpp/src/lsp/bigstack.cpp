#include "lsp/bigstack.h"

#include <iostream>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace thesis {
namespace lsp {

int runWithBigStack(const std::function<int()> &body, unsigned stackBytes) {
#ifdef _WIN32
  struct Pack {
    const std::function<int()> *body;
    int code;
  } pack{&body, 1};

  uintptr_t handle = _beginthreadex(
      nullptr, stackBytes,
      [](void *p) -> unsigned {
        auto *pack = static_cast<Pack *>(p);
        pack->code = (*pack->body)();
        return static_cast<unsigned>(pack->code);
      },
      &pack, 0, nullptr);
  if (handle == 0) {
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle));
  return pack.code;
#else
  struct Pack {
    const std::function<int()> *body;
    int code;
  } pack{&body, 1};

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, stackBytes);
  pthread_t thread;
  if (pthread_create(
          &thread, &attr,
          [](void *p) -> void * {
            auto *pack = static_cast<Pack *>(p);
            pack->code = (*pack->body)();
            return nullptr;
          },
          &pack) != 0) {
    pthread_attr_destroy(&attr);
    std::cerr << "无法创建主线程\n";
    return 1;
  }
  pthread_join(thread, nullptr);
  pthread_attr_destroy(&attr);
  return pack.code;
#endif
}

}  // namespace lsp
}  // namespace thesis
