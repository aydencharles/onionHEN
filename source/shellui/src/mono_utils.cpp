/* Copyright (C) 2025 OnionHEN / LightningMods
 *
 * Extracted from mono_utils.cpp for module locality.
 */

#include "hooked_funcs.hpp"
#include "external_symbols.hpp"
#include "ipc.hpp"
#include <cctype>
#include <cstring>
#include <string>
#include <vector>
#include <pthread.h>

extern "C" int sceKernelLoadStartModule(const char *name, size_t argc, const void *argv, uint32_t flags, uint32_t pOpt, int *pResid);
extern "C" int sceKernelDlsym(int lib, const char *name, void **func);

std::vector<unsigned char> encrypt_decrypt(const unsigned char *data, size_t size, const std::string &key) {
  std::vector<unsigned char> result(size);
  size_t key_len = key.size();

  for (size_t i = 0; i < size; ++i) {
    result[i] = data[i] ^ key[i % key_len];
  }
  return result;
}

namespace {

const std::string kBase64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

inline bool is_base64(unsigned char c) {
  return (isalnum(c) || (c == '+') || (c == '/'));
}

} // namespace

std::string base64_decode(const std::string &encoded_string) {
  int in_len = encoded_string.size();
  int i = 0, j = 0, in_ = 0;
  unsigned char char_array_4[4], char_array_3[3];
  std::string ret;

  while (in_len-- && (encoded_string[in_] != '=') &&
         is_base64(encoded_string[in_])) {
    char_array_4[i++] = encoded_string[in_];
    in_++;
    if (i == 4) {
      for (i = 0; i < 4; i++)
        char_array_4[i] = kBase64Chars.find(char_array_4[i]);

      char_array_3[0] =
          (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
      char_array_3[1] =
          ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
      char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];

      for (i = 0; (i < 3); i++)
        ret += char_array_3[i];
      i = 0;
    }
  }

  if (i) {
    for (j = i; j < 4; j++)
      char_array_4[j] = 0;

    for (j = 0; j < 4; j++)
      char_array_4[j] = kBase64Chars.find(char_array_4[j]);

    char_array_3[0] = (char_array_4[0] << 2) + ((char_array_4[1] & 0x30) >> 4);
    char_array_3[1] =
        ((char_array_4[1] & 0xf) << 4) + ((char_array_4[2] & 0x3c) >> 2);
    char_array_3[2] = ((char_array_4[2] & 0x3) << 6) + char_array_4[3];

    for (j = 0; (j < i - 1); j++)
      ret += char_array_3[j];
  }

  return ret;
}

int ItemzLaunchByUri(const char *uri)
{

  if (!uri)
    return -1;

  SceShellUIUtilLaunchByUriParam Param;
  Param.size = sizeof(SceShellUIUtilLaunchByUriParam);
  sceShellUIUtilInitialize();
  sceUserServiceGetForegroundUser((int *)&Param.userId);

  return sceShellUIUtilLaunchByUri(uri, &Param);
}

struct URIThreadData {
  std::string uri;  // Copy the string to avoid dangling pointers
};

void* GoToURIThread(void *arg) {
  URIThreadData* data = static_cast<URIThreadData*>(arg);
  
  ItemzLaunchByUri(data->uri.c_str());
  
  delete data;  // Clean up the allocated data
  pthread_exit(nullptr);
  return nullptr;
}

void GoToURI(const char* uri) {
  if (!uri) {
      LOG_DEBUG("GoToURI: URI is null");
      return;
  }
  
  // Create a copy of the URI data
  URIThreadData* data = new URIThreadData{std::string(uri)};
  
  pthread_t t;
  if (pthread_create(&t, nullptr, GoToURIThread, data) != 0) {
      LOG_ERROR("Failed to create thread for GoToURI");
      delete data;  // Clean up on failure
      return;
  }
  
  // Detach the thread so it cleans up automatically
  pthread_detach(t);
}

