#include <iostream>
#include <hex_match.hpp>

int main()
{
    // 缓冲区每个字节都是 0x09
    std::vector<std::uint8_t> buf(256, 0x09);

    std::vector<std::uint16_t> pattern = {
        (0xFF << 8) | 0x09,   // 第 1 字节：mask=0xFF, pattern=0x09（锚点，精确匹配）
        (0x0F << 8) | 0x19,   // 第 2 字节：mask=0x0F, pattern=0x19（非规范！0x10 位在 mask 之外）
    };

    const match_mode modes[] = {
        match_mode::scalar,
        match_mode::sse2,
        match_mode::sse41,
        match_mode::avx2,
    };
    const char* names[] = { "scalar", "sse2", "sse41", "avx2" };

    for (int i = 0; i < 4; ++i) {
        auto hit = search_pattern(buf,
                                  pattern, 1, modes[i]);
        printf("%-6s : %s (offset=%td)\n",
               names[i],
               hit == buf.data() + buf.size() ? "not found" : "FOUND",
               hit - buf.data());
    }

    return 0;
}