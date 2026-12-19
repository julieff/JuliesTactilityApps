// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "QrDecoder.h"

using namespace auth;

// otpauth://totp/bob?secret=MZXW6YTBOI
static const char* const CODE[] = {
    "#######..#..###.#..#..#######",
    "#.....#...#..###....#.#.....#",
    "#.###.#...##.#..####..#.###.#",
    "#.###.#..##.###...##..#.###.#",
    "#.###.#..#.#.##.#.#...#.###.#",
    "#.....#.#.#######.##..#.....#",
    "#######.#.#.#.#.#.#.#.#######",
    "..........###.#..##.#........",
    "#..#.##.####...##....#.#.....",
    "#.#.#...####..#####.#.#..#.##",
    "....#.#..####......#.#.#..##.",
    "........###.#.#.....##.##.##.",
    "#..##.#.........###..##..#..#",
    "#....#.###.##..#..###....#...",
    ".##..##.##..#...##..#.####.##",
    "#.#.#..###..#######.##.....#.",
    "##..###......##.#......#...#.",
    "..###..#.#.#...###..####..#.#",
    "#.#.#.#.##.###......##.#..###",
    "...###.#.#####.#####....##...",
    "#.#####.###...##.#..#####.##.",
    "........#.##.#.##.###...#####",
    "#######...#..##..##.#.#.####.",
    "#.....#.######..#...#...####.",
    "#.###.#..#..#.#.....######.##",
    "#.###.#.#.##.##.#.###.###.##.",
    "#.###.#...#..#...####..##.#.#",
    "#.....#..##...#.##.###..##.#.",
    "#######.#..#....#...#.##.#.#.",
};

static void collect(const char* text, void* context) {
    snprintf(static_cast<char*>(context), 128, "%s", text);
}

int main() {
    constexpr int MODULES = sizeof(CODE) / sizeof(CODE[0]);
    constexpr int SCALE = 4;
    constexpr int QUIET = 4;
    constexpr int SIZE = (MODULES + 2 * QUIET) * SCALE;

    QrDecoder decoder;
    char text[128] = {};
    uint8_t* image = decoder.begin(SIZE, SIZE);
    assert(image != nullptr);
    memset(image, 255, SIZE * SIZE);
    assert(decoder.scan(collect, text) == 0);

    for (int mirrored = 0; mirrored < 2; mirrored++) {
        image = decoder.begin(SIZE, SIZE);
        for (int y = 0; y < SIZE; y++) {
            for (int x = 0; x < SIZE; x++) {
                const int column = x / SCALE - QUIET;
                const int row = y / SCALE - QUIET;
                const bool dark = column >= 0 && column < MODULES && row >= 0 && row < MODULES && CODE[row][column] == '#';
                image[y * SIZE + (mirrored ? SIZE - 1 - x : x)] = dark ? 0 : 255;
            }
        }
        text[0] = '\0';
        assert(decoder.scan(collect, text) == 1);
        assert(strcmp(text, "otpauth://totp/bob?secret=MZXW6YTBOI") == 0);
    }

    // RGB565: white, black, pure green and pure red, keeping every second pixel
    const uint8_t pixels[] = { 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                               0xe0, 0x07, 0, 0, 0x00, 0xf8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t gray[4] = {};
    rgb565ToGray(pixels, 4, 4, 2, gray);
    assert(gray[0] >= 250 && gray[1] == 0);
    assert(gray[2] > 130 && gray[2] < 170);
    assert(gray[3] > 60 && gray[3] < 90);

    puts("QrTests passed");
    return 0;
}
