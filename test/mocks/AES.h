#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Mock AES128 class for testing
// Provides minimal interface to allow Utils.cpp to compile. It encrypts nothing, unless a test puts a block cipher
// in `encrypt` (test/test_delegate_seal has one).
class AES128 {
public:
  static inline void (*encrypt)(const uint8_t key[16], uint8_t* output, const uint8_t* input) = nullptr;
  static inline int cleared = 0;   // calls of clear(), which wipes the key schedule

  void setKey(const uint8_t* key, size_t keySize) { if (keySize == 16) memcpy(_key, key, 16); }
  void encryptBlock(uint8_t* output, const uint8_t* input) { if (encrypt) encrypt(_key, output, input); }
  void decryptBlock(uint8_t* output, const uint8_t* input) {}
  void clear() { cleared++; }

private:
  uint8_t _key[16] = {0};
};
