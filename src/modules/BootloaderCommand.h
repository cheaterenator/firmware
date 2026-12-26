#pragma once
#include <ctype.h>
#include <stddef.h>
#include <stdint.h>

enum class BootloaderCommand { None, Check, Install };

/// The whole message must be the command. Case and extra spaces do not matter: phone keyboards add both.
inline BootloaderCommand parseBootloaderCommand(const uint8_t *text, size_t len)
{
    static constexpr const char *WORDS[] = {"bootloader", "install", "yes"};
    size_t words = 0;
    for (size_t i = 0; i < len;) {
        if (isspace(text[i])) {
            i++;
            continue;
        }
        if (words == 3)
            return BootloaderCommand::None;
        for (const char *w = WORDS[words]; *w; w++, i++) {
            if (i >= len || tolower(text[i]) != *w)
                return BootloaderCommand::None;
        }
        if (i < len && !isspace(text[i]))
            return BootloaderCommand::None;
        words++;
    }
    return words == 3 ? BootloaderCommand::Install : words == 2 ? BootloaderCommand::Check : BootloaderCommand::None;
}
