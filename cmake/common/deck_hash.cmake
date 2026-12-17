# Writes the SHA-256 of EasyNoiseDeck.exe into a header for EasyNoise.exe.
# cmake -DIN=<EasyNoiseDeck.exe> -DOUT=<deck_hash.h> -P deck_hash.cmake
file(SHA256 "${IN}" _hash)
file(SIZE "${IN}" _size)
set(_text "/* Generated: checksum of EasyNoiseDeck.exe from the same build. */\n#pragma once\n#define EN_DECK_EXE_SHA256 L\"${_hash}\"\n#define EN_DECK_EXE_SIZE ${_size}\n")
if(EXISTS "${OUT}")
  file(READ "${OUT}" _old)
else()
  set(_old "")
endif()
if(NOT _old STREQUAL _text)
  file(WRITE "${OUT}" "${_text}")
endif()
