// The pointer's shapes (OK_WINDOW_CURSOR_*): white with an ink outline. 'X' is
// the outline, '.' the body, a space nothing.
#pragma once

#include <ok/uapi/window.h>
#include "canvas.hpp"

namespace ok::screen
{
struct CursorShape
{
    static constexpr int edge = 20;

    std::array<char, edge * edge> cells{};
    int width{};
    int height{};
    int hot_x{};
    int hot_y{};

    [[nodiscard]] constexpr char at(int x, int y) const
    {
        return cells[static_cast<std::size_t>(y * edge + x)];
    }

    constexpr char& at(int x, int y)
    {
        return cells[static_cast<std::size_t>(y * edge + x)];
    }
};

namespace shapes
{
template <std::size_t Rows, std::size_t Columns>
consteval CursorShape drawn(const char (&rows)[Rows][Columns], int hot_x, int hot_y)
{
    static_assert(Rows <= CursorShape::edge && Columns <= CursorShape::edge + 1);
    CursorShape shape{};
    shape.width = static_cast<int>(Columns) - 1;
    shape.height = static_cast<int>(Rows);
    shape.hot_x = hot_x;
    shape.hot_y = hot_y;
    for (int y = 0; y < shape.height; ++y)
    {
        for (int x = 0; x < shape.width; ++x)
        {
            shape.at(x, y) = rows[y][x];
        }
    }
    return shape;
}

consteval CursorShape turned(const CursorShape& from) // About the main diagonal.
{
    CursorShape shape{{}, from.height, from.width, from.hot_y, from.hot_x};
    for (int y = 0; y < shape.height; ++y)
    {
        for (int x = 0; x < shape.width; ++x)
        {
            shape.at(x, y) = from.at(y, x);
        }
    }
    return shape;
}

consteval CursorShape mirrored(const CursorShape& from) // Left to right.
{
    CursorShape shape{{}, from.width, from.height, from.width - 1 - from.hot_x, from.hot_y};
    for (int y = 0; y < shape.height; ++y)
    {
        for (int x = 0; x < shape.width; ++x)
        {
            shape.at(x, y) = from.at(from.width - 1 - x, y);
        }
    }
    return shape;
}

inline constexpr char arrow_rows[][13] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      XXXX  ",
};
inline constexpr char text_rows[][8] = {
    "XXX XXX",
    "X..X..X",
    "XXX.XXX",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "  X.X  ",
    "XXX.XXX",
    "X..X..X",
    "XXX XXX",
};
inline constexpr char hand_rows[][16] = {
    "    XX         ",
    "   X..X        ",
    "   X..X        ",
    "   X..X        ",
    "   X..X        ",
    "   X..XXX      ",
    "   X..X..XXX   ",
    "   X..X..X..XX ",
    " XXX..X..X..X.X",
    "X..X..X..X..X.X",
    "X...X.........X",
    " X............X",
    "  X...........X",
    "  X..........X ",
    "   X.........X ",
    "   X........X  ",
    "    X.......X  ",
    "    XXXXXXXXX  ",
};
inline constexpr char wait_rows[][14] = {
    "XXXXXXXXXXXXX",
    "X...........X",
    "XXXXXXXXXXXXX",
    " X.........X ",
    " X.........X ",
    " X..XXXXX..X ",
    "  X..XXX..X  ",
    "   X..X..X   ",
    "    X...X    ",
    "   X..X..X   ",
    "  X...X...X  ",
    " X....X....X ",
    " X...XXX...X ",
    " X..XXXXX..X ",
    "XXXXXXXXXXXXX",
    "X...........X",
    "XXXXXXXXXXXXX",
};
inline constexpr char cross_rows[][18] = {
    "       XXX       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "XXXXXXXX.XXXXXXXX",
    "X...............X",
    "XXXXXXXX.XXXXXXXX",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       X.X       ",
    "       XXX       ",
};
inline constexpr char move_rows[][20] = {
    "         X         ", "        X.X        ", "       X...X       ", "      X.....X      ", "      XXX.XXX      ",
    "        X.X        ", "   XX   X.X   XX   ", "  X.X   X.X   X.X  ", " X..XXXXX.XXXXX..X ", "X.................X",
    " X..XXXXX.XXXXX..X ", "  X.X   X.X   X.X  ", "   XX   X.X   XX   ", "        X.X        ", "      XXX.XXX      ",
    "      X.....X      ", "       X...X       ", "        X.X        ", "         X         ",
};
inline constexpr char vertical_rows[][12] = {
    "     X     ",
    "    X.X    ",
    "   X...X   ",
    "  X.....X  ",
    " X.......X ",
    " XXXX.XXXX ",
    "    X.X    ",
    "    X.X    ",
    "    X.X    ",
    "    X.X    ",
    "    X.X    ",
    " XXXX.XXXX ",
    " X.......X ",
    "  X.....X  ",
    "   X...X   ",
    "    X.X    ",
    "     X     ",
};
inline constexpr char diagonal_rows[][16] = {
    "XXXXXXXX       ",
    "X......X       ",
    "X.....X        ",
    "X....X         ",
    "X.....X        ",
    "X..X...X       ",
    "X.X X...X      ",
    "XX   X...X   XX",
    "      X...X X.X",
    "       X...X..X",
    "        X.....X",
    "         X....X",
    "        X.....X",
    "       X......X",
    "       XXXXXXXX",
};
inline constexpr auto arrow = drawn(arrow_rows, 1, 1);
inline constexpr auto text = drawn(text_rows, 3, 8);
inline constexpr auto hand = drawn(hand_rows, 4, 1);
inline constexpr auto wait = drawn(wait_rows, 6, 8);
inline constexpr auto cross = drawn(cross_rows, 8, 8);
inline constexpr auto move = drawn(move_rows, 9, 9);
inline constexpr auto vertical = drawn(vertical_rows, 5, 8);
inline constexpr auto horizontal = turned(vertical);
inline constexpr auto diagonal = drawn(diagonal_rows, 7, 7);
inline constexpr auto antidiagonal = mirrored(diagonal);
} // namespace shapes

// Null for OK_WINDOW_CURSOR_HIDDEN.
constexpr const CursorShape* cursor_shape(std::uint32_t cursor)
{
    switch (cursor)
    {
        case OK_WINDOW_CURSOR_TEXT:
            return &shapes::text;
        case OK_WINDOW_CURSOR_HAND:
            return &shapes::hand;
        case OK_WINDOW_CURSOR_WAIT:
            return &shapes::wait;
        case OK_WINDOW_CURSOR_CROSS:
            return &shapes::cross;
        case OK_WINDOW_CURSOR_MOVE:
            return &shapes::move;
        case OK_WINDOW_CURSOR_HORIZONTAL:
            return &shapes::horizontal;
        case OK_WINDOW_CURSOR_VERTICAL:
            return &shapes::vertical;
        case OK_WINDOW_CURSOR_DIAGONAL:
            return &shapes::diagonal;
        case OK_WINDOW_CURSOR_ANTIDIAGONAL:
            return &shapes::antidiagonal;
        case OK_WINDOW_CURSOR_HIDDEN:
            return nullptr;
        default:
            return &shapes::arrow;
    }
}
} // namespace ok::screen
