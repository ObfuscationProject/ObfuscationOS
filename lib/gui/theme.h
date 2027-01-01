/*
 * 朱印夜墨 (Cinnabar seal on night ink): the desktop's visual tokens
 * (docs/design/ART_DIRECTION.md, decision 0008).
 *
 * One header for every surface that draws the desktop: the okgui
 * applications today, the compositor's server-side decorations, panel,
 * greeter and wallpaper later. It depends on nothing (no okgui, no libc
 * types beyond integer constants), so a C or C++ program can include it
 * alone. Colours are 0x00RRGGBB, the XRGB8888 pixel convention of wl_shm;
 * metrics are pixels at scale 1. Values are macros so they work in
 * initialisers, switch labels and static assertions alike.
 *
 * Rendering rules: flat fills, 1 px lines, rounded rectangles and hard
 * offset shadows (an offset copy of the shape in OK_THEME_SHADOW). No blur,
 * no gradients, no translucency.
 */
#ifndef OK_THEME_H
#define OK_THEME_H

/* ---- colours ------------------------------------------------------------ */

#define OK_THEME_INK 0x161a24u       /* desktop background; borders on paper */
#define OK_THEME_DAI 0x222a3cu       /* bars, panels, notifications */
#define OK_THEME_PAPER 0xf4eee1u     /* window body */
#define OK_THEME_PAPER_HI 0xfffcf5u  /* text areas, inputs */
#define OK_THEME_AGED 0xe6dcc6u      /* title bars, status bars, separators */
#define OK_THEME_AGED_LINE 0xcfc3a8u /* lines on aged */
#define OK_THEME_CINNABAR 0xc8402au  /* accent: seal, close, primary, focus */
#define OK_THEME_GAMBOGE 0xe3a93bu   /* highlight on dark: prompt, cursor */
#define OK_THEME_TEXT 0x2a2620u      /* text on paper */
#define OK_THEME_MUTED 0x6b6358u     /* secondary text on paper */
#define OK_THEME_SMOKE 0x8a8f9cu     /* secondary text on ink */
#define OK_THEME_LINE_DARK 0x3a4358u /* lines on ink */
#define OK_THEME_SHADOW 0x0b0d13u    /* hard shadows */

/* Derived roles. */
/* Secondary text on aged (status bars): muted is 4.34:1 there, below the
 * 4.5:1 floor, so status text uses this darker step (5.0:1). */
#define OK_THEME_MUTED_ON_AGED 0x615a4fu
#define OK_THEME_TITLE_INACTIVE 0xd9cfb8u      /* unfocused title bar */
#define OK_THEME_TITLE_INACTIVE_TEXT 0x4a443au /* its text */
#define OK_THEME_TERM_BG 0x1b2030u             /* terminal body */
#define OK_THEME_TERM_FG 0xe8e2d4u             /* terminal text */
#define OK_THEME_NOTE_TEXT 0xc9c3b6u           /* notification body on dai */
#define OK_THEME_MOUNTAIN_FAR 0x1c2130u        /* wallpaper layers */
#define OK_THEME_MOUNTAIN_NEAR 0x222a3cu
#define OK_THEME_WATERMARK 0x2e374cu /* wallpaper seal watermark */

/* Syntax on paper. */
#define OK_THEME_CODE_KEYWORD 0x833820u
#define OK_THEME_CODE_STRING 0x366448u
#define OK_THEME_CODE_NUMBER 0x67447fu
#define OK_THEME_CODE_PROPERTY 0x265477u

/* Syntax on ink and dai. */
#define OK_THEME_CODE_KEYWORD_DARK 0xffaa85u
#define OK_THEME_CODE_STRING_DARK 0xa9d79fu
#define OK_THEME_CODE_NUMBER_DARK 0xe5b4f3u
#define OK_THEME_CODE_PROPERTY_DARK 0x9acfffu

#define OK_THEME_ANSI_NORMAL                                                                                           \
    OK_THEME_INK, OK_THEME_CINNABAR, 0x6f9a5bu, OK_THEME_GAMBOGE, 0x5b7fb0u, 0x9d6b9eu, 0x5f9ea0u, OK_THEME_NOTE_TEXT
#define OK_THEME_ANSI_BRIGHT                                                                                           \
    OK_THEME_SMOKE, 0xe0614au, 0x8fbf77u, 0xf2c46au, 0x7fa2d4u, 0xbf8fbfu, 0x84c2c4u, OK_THEME_PAPER_HI

/* ---- metrics ------------------------------------------------------------- */

#define OK_THEME_UNIT 4 /* spacing grid; usually 8, 16 or 24 */
#define OK_THEME_RADIUS_CONTROL 6
#define OK_THEME_RADIUS_WINDOW 8
#define OK_THEME_RADIUS_ICON 12 /* at 60 px */
/* The specified 1.5 px border is drawn 2 px wide at scale 1 for windows and
 * 1 px for controls (no fractional pixels without coverage blending). */
#define OK_THEME_BORDER_WINDOW 2
#define OK_THEME_BORDER_CONTROL 1
#define OK_THEME_BORDER_FOCUS 2  /* a focused control: cinnabar */
#define OK_THEME_SHADOW_WINDOW 5 /* hard shadow offset, right and down */
#define OK_THEME_SHADOW_BUTTON 3
#define OK_THEME_TITLE_HEIGHT 32  /* title bar, including the focus line */
#define OK_THEME_FOCUS_LINE 3     /* cinnabar line atop a focused window */
#define OK_THEME_CLOSE_SIZE 24    /* cinnabar square with a paper cross */
#define OK_THEME_STATUS_HEIGHT 24 /* status bar */
#define OK_THEME_PANEL_HEIGHT 34  /* the panel along the top edge */
#define OK_THEME_SEAL_SIZE 28     /* notification seal tile */
#define OK_THEME_SEAL_PANEL 20    /* the seal on the panel's menu button */
#define OK_THEME_CARD_WIDTH 400   /* the greeter's card */
#define OK_THEME_RADIUS_CARD 10
#define OK_THEME_SHADOW_CARD 7
#define OK_THEME_SEAL_CARD 72

/* ---- type ----------------------------------------------------------------- */

#define OK_THEME_FONT_TITLE 15 /* heavy serif; bold sans until a serif CJK face ships */
#define OK_THEME_FONT_UI 14    /* 14-17 */
#define OK_THEME_FONT_STATUS 12
#define OK_THEME_FONT_TERMINAL 15
#define OK_THEME_FONT_HEADING 24 /* the greeter's card, dialogs */
#define OK_THEME_FONT_CLOCK 88   /* the greeter's clock; half on small outputs */
#define OK_THEME_FONT_DATE 17

#endif
