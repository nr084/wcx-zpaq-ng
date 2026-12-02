#include "libzpaq.h"
#include <cstdio>
#include <cstdlib>

void libzpaq::error(const char* message) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
}

int main() {
    libzpaq::StringBuffer input, archive;
    input.write("ZPAQ UTF-8", 10);
    libzpaq::compressBlock(&input, &archive, "0", "\xf0\x9f\x8c\x8c.txt");
    FILE* file = std::fopen("tests/fixtures/utf8.zpaq", "wb");
    if (!file) return 1;
    const bool complete = std::fwrite(archive.data(), 1, archive.size(), file) == archive.size();
    return std::fclose(file) || !complete;
}
