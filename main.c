#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <pty.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <X11/XF86keysym.h>
#include <ctype.h>
#include <X11/extensions/XShm.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <pwd.h>
#include <signal.h>
#include <limits.h>
#include <wchar.h>
#include <locale.h>
#include <math.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <hb.h>
#include <hb-ft.h>

#ifndef DATADIR
#define DATADIR "/usr/local/share"
#endif

#ifndef VERSION
#define VERSION "0.2.1"
#endif

#define DEFAULT_COLS 90
#define DEFAULT_ROWS 28
#define DEFAULT_PADDING 12
// kitty's window_margin_width default from the user's config, in points;
// converted to pixels with the display DPI once it is known
#define DEFAULT_MARGIN_PT 21.75
static int padding = DEFAULT_PADDING;
static int padding_x = DEFAULT_PADDING;
static int padding_y = DEFAULT_PADDING;
static int padding_user_set = 0;
#define CLEAN_MASK(s) ((s) & ~(LockMask | Mod2Mask))
#define MAX_HIST_CAP 262144  // absolute scrollback capacity ceiling

// Default Palette
#define DEFAULT_COLOR_BG      0x000F0F11 // Awesthetic dark frosted
#define DEFAULT_COLOR_FG      0x00CCD0D9 // Awesthetic light gray
#define DEFAULT_COLOR_CURSOR  0x00FFFFFF // Fixed White
#define DEFAULT_COLOR_SEL_BG  0x008AB4F8 // Awesthetic accent blue
#define DEFAULT_COLOR_SEL_FG  0x000F0F11 // Dark text on accent
#define DEFAULT_COLOR_HUD_BG  0x001A1A1D // Matches palette color0
#define DEFAULT_COLOR_HUD_FG  0x00CCD0D9 // Matches palette foreground

// Standard ANSI 16-color palette — "Awesthetic Pro - Dark Frosted"
static const uint32_t default_ansi_palette[16] = {
    0x001A1A1D, // 0:  Black
    0x009C474C, // 1:  Red
    0x00589979, // 2:  Green
    0x00D4A85C, // 3:  Yellow
    0x008AB4F8, // 4:  Blue (accent)
    0x00B48EAD, // 5:  Magenta
    0x006BB8D4, // 6:  Cyan
    0x00CCD0D9, // 7:  White
    0x00212125, // 8:  Bright Black
    0x00F85E4D, // 9:  Bright Red
    0x007AB89A, // 10: Bright Green
    0x00F1CF8A, // 11: Bright Yellow
    0x00A8CCFA, // 12: Bright Blue
    0x00D4A6D0, // 13: Bright Magenta
    0x008AD4F0, // 14: Bright Cyan
    0x00EBF0FF  // 15: Bright White
};

static uint32_t color_bg = DEFAULT_COLOR_BG;
static uint32_t color_fg = DEFAULT_COLOR_FG;
static uint32_t color_sel_bg = DEFAULT_COLOR_SEL_BG;
static uint32_t color_sel_fg = DEFAULT_COLOR_SEL_FG;
static uint32_t color_hud_bg = DEFAULT_COLOR_HUD_BG;
static uint32_t color_hud_fg = DEFAULT_COLOR_HUD_FG;

#define COLOR_BG color_bg
#define COLOR_FG color_fg
#define COLOR_CURSOR 0x00FFFFFF
#define COLOR_SEL_BG color_sel_bg
#define COLOR_SEL_FG color_sel_fg
#define COLOR_HUD_BG color_hud_bg
#define COLOR_HUD_FG color_hud_fg

static uint32_t ansi_palette[16] = {
    0x001A1A1D, 0x009C474C, 0x00589979, 0x00D4A85C,
    0x008AB4F8, 0x00B48EAD, 0x006BB8D4, 0x00CCD0D9,
    0x00212125, 0x00F85E4D, 0x007AB89A, 0x00F1CF8A,
    0x00A8CCFA, 0x00D4A6D0, 0x008AD4F0, 0x00EBF0FF
};

// sRGB <-> linear conversion LUTs for gamma-correct text blending.
// Kitty blends glyphs in linear space on Linux (its text_composition_strategy
// default is the identity there); a gamma-2.0 square/sqrt approximation crushes
// dark backgrounds differently and softens glyph edges, so we use the true
// sRGB transfer function. srgb_to_linear_lut maps an sRGB byte to linear on a
// 0..65535 scale; linear_to_srgb_lut maps that scale back to an sRGB byte.
static uint16_t srgb_to_linear_lut[256];
static uint8_t linear_to_srgb_lut[65536];
static int gamma_lut_inited = 0;

static void init_gamma_lut(void) {
    if (gamma_lut_inited) return;
    for (int i = 0; i < 256; i++) {
        double v = i / 255.0;
        double lin = (v <= 0.04045) ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
        srgb_to_linear_lut[i] = (uint16_t)(lin * 65535.0 + 0.5);
    }
    for (int i = 0; i < 65536; i++) {
        double v = i / 65535.0;
        double srgb = (v <= 0.0031308) ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
        linear_to_srgb_lut[i] = (uint8_t)(srgb * 255.0 + 0.5);
    }
    gamma_lut_inited = 1;
}

static volatile sig_atomic_t sig_reload_theme = 0;

static void handle_sigusr1(int sig) {
    (void)sig;
    sig_reload_theme = 1;
}

#define FLAG_BOLD       (1 << 0)
#define FLAG_UNDERLINE  (1 << 1)
#define FLAG_INVERSE    (1 << 2)
#define FLAG_WIDE       (1 << 3)
#define FLAG_WIDE_DUMMY (1 << 4)

// ============================================================================
// Kitty Keyboard Protocol (progressive enhancement)
// Ported from kitty's key_encoding.c / keys.c / screen.c flag stack:
// https://sw.kovidgoyal.net/kitty/keyboard-protocol/
// ============================================================================

// Enhancement flags (set by the application via CSI = flags ; mode u)
#define KBD_FLAG_DISAMBIGUATE 1u    // 0b1:      report ambiguous keys as CSI u
#define KBD_FLAG_EVENT_TYPES  2u    // 0b10:     report press/repeat/release events
#define KBD_FLAG_ALTERNATES   4u    // 0b100:    report shifted/alternate keys
#define KBD_FLAG_ALL_KEYS     8u    // 0b1000:   report all keys as escape codes
#define KBD_FLAG_TEXT         16u   // 0b10000:  report associated text
#define KBD_FLAG_SERIALS      32u   // 0b100000: report event serial numbers
#define KBD_SUPPORTED_FLAGS   0x3fu
#define KBD_FLAG_STACK_SIZE   8
#define KBD_KEY_BUFFER_SIZE   256

// Protocol modifier bitfield (wire encoding is bitfield + 1)
#define KBD_MOD_SHIFT   1u
#define KBD_MOD_ALT     2u
#define KBD_MOD_CTRL    4u
#define KBD_MOD_SUPER   8u
#define KBD_MOD_HYPER   16u
#define KBD_MOD_META    32u
#define KBD_MOD_CAPS    64u
#define KBD_MOD_NUMLOCK 128u
#define KBD_LOCK_MASK   (KBD_MOD_CAPS | KBD_MOD_NUMLOCK)

// Key event types
#define KBD_ACT_PRESS   0
#define KBD_ACT_REPEAT  1
#define KBD_ACT_RELEASE 2

// Functional key codes, Unicode PUA range (same values as kitty/GLFW)
#define KFK_FIRST               0xE000u
#define KFK_LAST                0xE06Eu
#define KFK_ESCAPE              0xe000u
#define KFK_ENTER               0xe001u
#define KFK_TAB                 0xe002u
#define KFK_BACKSPACE           0xe003u
#define KFK_INSERT              0xe004u
#define KFK_DELETE              0xe005u
#define KFK_LEFT                0xe006u
#define KFK_RIGHT               0xe007u
#define KFK_UP                  0xe008u
#define KFK_DOWN                0xe009u
#define KFK_PAGE_UP             0xe00au
#define KFK_PAGE_DOWN           0xe00bu
#define KFK_HOME                0xe00cu
#define KFK_END                 0xe00du
#define KFK_CAPS_LOCK           0xe00eu
#define KFK_SCROLL_LOCK         0xe00fu
#define KFK_NUM_LOCK            0xe010u
#define KFK_PRINT_SCREEN        0xe011u
#define KFK_PAUSE               0xe012u
#define KFK_MENU                0xe013u
#define KFK_F1                  0xe014u
#define KFK_F2                  0xe015u
#define KFK_F3                  0xe016u
#define KFK_F4                  0xe017u
#define KFK_F5                  0xe018u
#define KFK_F6                  0xe019u
#define KFK_F7                  0xe01au
#define KFK_F8                  0xe01bu
#define KFK_F9                  0xe01cu
#define KFK_F10                 0xe01du
#define KFK_F11                 0xe01eu
#define KFK_F12                 0xe01fu
#define KFK_F13                 0xe020u
#define KFK_F14                 0xe021u
#define KFK_F15                 0xe022u
#define KFK_F16                 0xe023u
#define KFK_F17                 0xe024u
#define KFK_F18                 0xe025u
#define KFK_F19                 0xe026u
#define KFK_F20                 0xe027u
#define KFK_F21                 0xe028u
#define KFK_F22                 0xe029u
#define KFK_F23                 0xe02au
#define KFK_F24                 0xe02bu
#define KFK_F25                 0xe02cu
#define KFK_F26                 0xe02du
#define KFK_F27                 0xe02eu
#define KFK_F28                 0xe02fu
#define KFK_F29                 0xe030u
#define KFK_F30                 0xe031u
#define KFK_F31                 0xe032u
#define KFK_F32                 0xe033u
#define KFK_F33                 0xe034u
#define KFK_F34                 0xe035u
#define KFK_F35                 0xe036u
#define KFK_KP_0                0xe037u
#define KFK_KP_1                0xe038u
#define KFK_KP_2                0xe039u
#define KFK_KP_3                0xe03au
#define KFK_KP_4                0xe03bu
#define KFK_KP_5                0xe03cu
#define KFK_KP_6                0xe03du
#define KFK_KP_7                0xe03eu
#define KFK_KP_8                0xe03fu
#define KFK_KP_9                0xe040u
#define KFK_KP_DECIMAL          0xe041u
#define KFK_KP_DIVIDE           0xe042u
#define KFK_KP_MULTIPLY         0xe043u
#define KFK_KP_SUBTRACT         0xe044u
#define KFK_KP_ADD              0xe045u
#define KFK_KP_ENTER            0xe046u
#define KFK_KP_EQUAL            0xe047u
#define KFK_KP_SEPARATOR        0xe048u
#define KFK_KP_LEFT             0xe049u
#define KFK_KP_RIGHT            0xe04au
#define KFK_KP_UP               0xe04bu
#define KFK_KP_DOWN             0xe04cu
#define KFK_KP_PAGE_UP          0xe04du
#define KFK_KP_PAGE_DOWN        0xe04eu
#define KFK_KP_HOME             0xe04fu
#define KFK_KP_END              0xe050u
#define KFK_KP_INSERT           0xe051u
#define KFK_KP_DELETE           0xe052u
#define KFK_KP_BEGIN            0xe053u
#define KFK_MEDIA_PLAY          0xe054u
#define KFK_MEDIA_PAUSE         0xe055u
#define KFK_MEDIA_PLAY_PAUSE    0xe056u
#define KFK_MEDIA_REVERSE       0xe057u
#define KFK_MEDIA_STOP          0xe058u
#define KFK_MEDIA_FAST_FORWARD  0xe059u
#define KFK_MEDIA_REWIND        0xe05au
#define KFK_MEDIA_TRACK_NEXT    0xe05bu
#define KFK_MEDIA_TRACK_PREVIOUS 0xe05cu
#define KFK_MEDIA_RECORD        0xe05du
#define KFK_LOWER_VOLUME        0xe05eu
#define KFK_RAISE_VOLUME        0xe05fu
#define KFK_MUTE_VOLUME         0xe060u
#define KFK_LEFT_SHIFT          0xe061u
#define KFK_LEFT_CONTROL        0xe062u
#define KFK_LEFT_ALT            0xe063u
#define KFK_LEFT_SUPER          0xe064u
#define KFK_LEFT_HYPER          0xe065u
#define KFK_LEFT_META           0xe066u
#define KFK_RIGHT_SHIFT         0xe067u
#define KFK_RIGHT_CONTROL       0xe068u
#define KFK_RIGHT_ALT           0xe069u
#define KFK_RIGHT_SUPER         0xe06au
#define KFK_RIGHT_HYPER         0xe06bu
#define KFK_RIGHT_META          0xe06cu
#define KFK_ISO_LEVEL3_SHIFT    0xe06du
#define KFK_ISO_LEVEL5_SHIFT    0xe06eu

typedef struct {
    uint32_t codepoint;
    uint32_t fg;
    uint32_t bg;
    uint8_t flags;
} Cell;

enum TermState {
    STATE_NORMAL,
    STATE_ESC,
    STATE_CSI,
    STATE_OSC,
    STATE_APC,
    STATE_CHARSET
};

#define MAX_CSI_PARAMS 16

typedef struct {
    Cell *primary_grid;
    Cell *alt_grid;
    Cell *grid;
    int is_alt_screen;
    uint8_t *prompt_kind;  // per-line OSC 133 prompt marks (primary screen)

    int cols, rows;
    int cursor_x, cursor_y;
    int saved_cursor_x, saved_cursor_y;
    int wrap_pending;         // deferred auto-wrap: cursor sits on the last cell,
                              // next printable char wraps to col 0 of the next line
    int saved_wrap_pending;   // wrap_pending captured by ESC 7
    int top_margin, bottom_margin;
    int cursor_visible;
    uint32_t cur_fg, cur_bg;
    uint8_t cur_flags;

    enum TermState state;
    int csi_params[MAX_CSI_PARAMS];
    int csi_nparams;
    int csi_has_param;
    int csi_private;
    int csi_has_dollar;   // '$' intermediate seen in this CSI (DECRQM syntax)

    char *osc_buf;  // lazily allocated; grows for large OSC 52 payloads
    size_t osc_len;
    size_t osc_cap;

    uint32_t utf8_cp;
    int utf8_remain;

    // Kitty keyboard protocol: flag stack, one per screen (like kitty)
    uint8_t kbd_flags_main[KBD_FLAG_STACK_SIZE];
    uint8_t kbd_flags_alt[KBD_FLAG_STACK_SIZE];
    uint8_t *kbd_flags;  // active stack
} Terminal;

static Terminal live_term;
static Terminal replay_term;

static int cols = DEFAULT_COLS;
static int rows = DEFAULT_ROWS;
static uint8_t *dirty = NULL;
static int dirty_cap = 0;   // rows the dirty[] array can index (<= rows)

// Rows rendered into pixels[] since the last Wayland commit. Recorded at draw
// time — exactly where dirty[r] is cleared — so the set wayland_present()
// copies/damages can never diverge from what was actually drawn (foot records
// per-row damage this way). present_force_full covers dirty-all repaints,
// refows, and rows too large to index: next commit then copies the whole frame.
static uint8_t *rendered_rows = NULL;
static int rendered_rows_cap = 0;
static unsigned long rendered_since_commit = 0; // fast pending-check counter
static int present_force_full = 0;
static int dirty_all = 1;

static inline void mark_line_dirty(int r, int max_r) {
    if (dirty && r >= 0 && r < max_r && r < dirty_cap) {
        dirty[r] = 1;
    }
}

static int prev_cursor_x = 0;
static int prev_cursor_y = 0;

// Scrollback Buffer: static capacity MAX_HIST_CAP, runtime limit hist_max
// (configurable); lines are allocated on demand up to hist_max.
static Cell *history[MAX_HIST_CAP];
static int hist_cols[MAX_HIST_CAP];
static int hist_max = 8192;
static int hist_head = 0;
static int hist_count = 0;
static int scroll_offset = 0;

// Font shaping & rendering polish
static hb_font_t *hb_font = NULL;
static int hinting_mode = 2;          // 0=none, 1=light, 2=full (default)
static double window_opacity = 1.0;   // _NET_WM_WINDOW_OPACITY (1.0 = opaque)

// Font Metrics & Scaling
static int font_pt = 11;
static int default_font_pt = 11;
static char config_font_family[128] = {0};
static int display_dpi = 96;

static void update_display_dpi(Display *d) {
    if (!d) return;
    int screen = DefaultScreen(d);
    int w_px = DisplayWidth(d, screen);
    int w_mm = DisplayWidthMM(d, screen);
    if (w_mm > 0) {
        int dpi = (int)((w_px * 25.4) / w_mm + 0.5);
        if (dpi >= 72 && dpi <= 400) {
            display_dpi = dpi;
        }
    }
}

static inline int pt_to_px(int pt) {
    int px = (int)((pt * display_dpi) / 72.0 + 0.5);
    return (px < 6) ? 6 : px;
}

// Size a face exactly the way kitty does (freetype.c set_size_for_face):
// FT_Set_Char_Size with the point size in 26.6 fixed-point units and the
// logical DPI. This resolves fractional pixel sizes the same way kitty's
// cell metrics do.
static void set_face_font_size(FT_Face face, int pt) {
    if (!face) return;
    FT_F26Dot6 h = (FT_F26Dot6)ceil((double)pt * 64.0);
    FT_UInt dpi = (FT_UInt)display_dpi;
    if (dpi < 1) dpi = 96;
    FT_Set_Char_Size(face, 0, h, dpi, dpi);
}

// Compute cell width and height exactly the way kitty does (freetype.c
// calc_cell_width / calc_cell_height). The previous code used the 'M' advance
// and size->metrics.height >> 6, which truncates; kitty takes the max ASCII
// advance (ceiled) for width and ceil(FT_MulFix(face->height, y_scale)/64) for
// height, yielding a cell one pixel taller and matching kitty's layout.
static void compute_cell_metrics(FT_Face face, int *out_w, int *out_h) {
    int load = FT_LOAD_DEFAULT;
    if (hinting_mode == 0) load |= FT_LOAD_NO_HINTING;
    else if (hinting_mode == 1) load |= FT_LOAD_TARGET_LIGHT;
    else load |= FT_LOAD_TARGET_NORMAL;

    int w = 0;
    for (int i = 32; i < 128; i++) {
        FT_UInt gi = FT_Get_Char_Index(face, i);
        if (!gi) continue;
        if (FT_Load_Glyph(face, gi, load) != 0) continue;
        int a = (int)ceilf((float)face->glyph->metrics.horiAdvance / 64.f);
        if (a > w) w = a;
    }
    if (w <= 0) w = (int)ceilf((float)face->size->metrics.max_advance / 64.f);
    if (w <= 0) w = 8;

    int h = (int)ceil((double)FT_MulFix(face->height, face->size->metrics.y_scale) / 64.0);
    if (h <= 0) h = 16;

    *out_w = w;
    *out_h = h;
}
static int char_w = 11;
static int char_h = 24;
static int ascender_px = 19;
static int win_w = 0;
static int win_h = 0;
static uint32_t *pixels = NULL;

static int pty_master = -1;

static inline void pty_write(int fd, const void *buf, size_t count) {
    if (fd < 0 || !buf || count == 0) return;
    const char *p = (const char *)buf;
    while (count > 0) {
        ssize_t n = write(fd, p, count);
        if (n <= 0) break;
        p += n;
        count -= (size_t)n;
    }
}
static int in_sync_update = 0;
static uint64_t sync_update_start_us = 0;
static int app_cursor_keys = 0;
static int decarm_mode = 1;  // DECSET 8: auto-repeat (on by default)
enum MouseMode {
    MOUSE_MODE_OFF          = 0,
    MOUSE_MODE_NORMAL       = 1000,
    MOUSE_MODE_BUTTON_EVENT = 1002,
    MOUSE_MODE_ANY_EVENT    = 1003
};
static int mouse_mode = MOUSE_MODE_OFF;
static int mouse_sgr = 0;        // 1=SGR 1006 extended mode
static int focus_tracking = 0;   // DECSET/DECRST 1004: report focus via \e[I / \e[O
// Alt-screen wheel behavior when the app has NO mouse tracking enabled:
// synthesize Up/Down arrow keys. Opt-in (default off, matching
// kitty/alacritty/st): on by default it hijacked scrolling in TUIs like
// vim/mc/ranger where arrows mean "move cursor", not "scroll".
static int alt_screen_wheel_arrows = 0;
static int bracketed_paste = 0;  // DECSET 2004
static int default_cursor_style = 6;
static int cursor_style = 6;     // DECSCUSR: 0=default, 1..2=block, 3..4=underline, 5..6=beam
static int default_cursor_blink = 0;
static int cursor_blink_enabled = 0;
static int cursor_blink_state = 1;

// Encode and send one mouse event to the pty in whichever protocol the app
// enabled: SGR 1006 when available, else legacy X10. btn is the xterm-style
// code (0/1/2 buttons, 3 release-motion, 64/65 wheel, |4 shift |8 meta
// |16 control). Legacy encoding caps coordinates at 222 so the 32+value
// bytes stay in range; previously wheel events (btn>=32) were silently
// dropped in legacy mode.
static void send_mouse_event(int btn, int c, int r, unsigned int xmods, int is_release) {
    if (xmods & ShiftMask)   btn |= 4;
    if (xmods & Mod1Mask)    btn |= 8;
    if (xmods & ControlMask) btn |= 16;
    char mbuf[32];
    int mlen;
    if (mouse_sgr) {
        mlen = snprintf(mbuf, sizeof(mbuf), "\x1b[<%d;%d;%d%c", btn, c + 1, r + 1,
                        is_release ? 'm' : 'M');
    } else {
        // Clamp so the encoded position bytes (33+value) stay <= 254,
        // keeping every byte out of the 0x80-0xFF range xterm avoids here.
        int cc = (c > 221) ? 221 : c;
        int rr = (r > 221) ? 221 : r;
        mlen = snprintf(mbuf, sizeof(mbuf), "\x1b[M%c%c%c", is_release ? 32 + 3 : 32 + btn,
                        33 + cc, 33 + rr);
    }
    if (mlen > 0 && pty_master >= 0) pty_write(pty_master, mbuf, (size_t)mlen);
}

// Cursor trail animation settings (kitty-compatible option names)
static void cursor_trail_reset(void);
static int cursor_trail_ms = 1;        // trail triggers for cursors settled this many ms; 0 = off
static float cursor_trail_decay_fast = 0.1f;  // fastest corner decay (seconds)
static float cursor_trail_decay_slow = 0.4f;  // slowest corner decay (seconds)
static int cursor_trail_frame_active = 0;     // set by render_frame for poll pacing
static uint64_t last_cursor_blink_us = 0;

// Selection & Clipboard
static int sel_active = 0;

// OSC 133 shell integration: per-line prompt marks (kitty's PromptKind)
#define PK_NONE             0
#define PK_OUTPUT_START     1   // OSC 133;C — command output began
#define PK_PROMPT_START     2   // OSC 133;A — new shell prompt
#define PK_SECONDARY_PROMPT 3   // OSC 133;A;k=s — continuation prompt (PS2)

static int prompt_supports_click_events = 0;  // shell declared click_events=1/2
static int prompt_relative_click = 0;         // click_events=2: y relative to prompt start
static int prompt_special_keys = 0;           // special_key=1: shell binds CSI 1u / CSI 1;1u
static int shell_integration = 1;             // set up kitty shell integration env at spawn
static uint64_t last_focus_us = 0;            // focus guard for click-to-move (kitty #4128)
static int sel_start_c = -1, sel_start_r = -1;
static int sel_end_c = -1, sel_end_r = -1;
static char *sel_text = NULL;
static Time last_click_time = 0;
static int last_click_c = -1;
static int last_click_r = -1;
static int click_count = 0;

enum {
    CLIPBOARD_FETCH_NONE = 0,
    CLIPBOARD_FETCH_PASTE = 1,
    CLIPBOARD_FETCH_QUERY = 2
};
static int clipboard_fetch_mode = CLIPBOARD_FETCH_NONE;
static char osc52_query_where = 'c';

static Atom atom_clipboard = 0;
static Atom atom_utf8 = 0;
static Atom atom_targets = 0;
static Atom atom_sel_data = 0;
static Atom atom_net_wm_name = 0;
static Atom atom_net_wm_icon_name = 0;
static Atom atom_net_wm_pid = 0;

// Modifiers and Keybindings
enum {
    BIND_MOD_CTRL  = (1 << 0),
    BIND_MOD_SHIFT = (1 << 1),
    BIND_MOD_ALT   = (1 << 2),
    BIND_MOD_SUPER = (1 << 3),
    BIND_MOD_MOD2  = (1 << 4),
    BIND_MOD_MOD3  = (1 << 5),
    BIND_MOD_MOD5  = (1 << 6)
};

enum {
    ACTION_NONE = 0,
    ACTION_COPY,
    ACTION_PASTE
};

typedef struct {
    unsigned int mods;
    KeySym ksym;
    int action;
} KeyBinding;

#define MAX_KEYBINDINGS 64
static KeyBinding keybindings[MAX_KEYBINDINGS];
static int keybinding_count = 0;
static unsigned int super_mod_mask = Mod4Mask;
static unsigned int alt_mod_mask = Mod1Mask;
static unsigned int hyper_mod_mask = 0;
static unsigned int meta_mod_mask = 0;
static int debug_keyboard = 0;

static inline int is_modifier_keysym(KeySym ksym) {
    return IsModifierKey(ksym) || ksym == XK_Scroll_Lock;
}

static void detect_modifier_masks(Display *d) {
    if (!d) return;
    XModifierKeymap *modmap = XGetModifierMapping(d);
    if (!modmap) return;
    for (int m = 0; m < 8; m++) {
        for (int k = 0; k < modmap->max_keypermod; k++) {
            KeyCode kc = modmap->modifiermap[m * modmap->max_keypermod + k];
            if (!kc) continue;
            KeySym ks = XkbKeycodeToKeysym(d, kc, 0, 0);
            if (ks == XK_Super_L || ks == XK_Super_R) {
                super_mod_mask = (1U << m);
            } else if (ks == XK_Alt_L || ks == XK_Alt_R) {
                alt_mod_mask = (1U << m);
            } else if (ks == XK_Hyper_L || ks == XK_Hyper_R) {
                hyper_mod_mask = (1U << m);
            } else if (ks == XK_Meta_L || ks == XK_Meta_R) {
                meta_mod_mask = (1U << m);
            }
        }
    }
    XFreeModifiermap(modmap);
}

static KeySym parse_keysym_name(const char *name) {
    if (!name || !*name) return NoSymbol;
    if (strlen(name) == 1) {
        char ch = (char)tolower((unsigned char)name[0]);
        if (ch >= 'a' && ch <= 'z') return (KeySym)(XK_a + (ch - 'a'));
        if (ch >= '0' && ch <= '9') return (KeySym)(XK_0 + (ch - '0'));
    }
    if (strcasecmp(name, "insert") == 0) return XK_Insert;
    if (strcasecmp(name, "kp_insert") == 0) return XK_KP_Insert;
    if (strcasecmp(name, "delete") == 0 || strcasecmp(name, "del") == 0) return XK_Delete;
    if (strcasecmp(name, "return") == 0 || strcasecmp(name, "enter") == 0) return XK_Return;
    if (strcasecmp(name, "backspace") == 0) return XK_BackSpace;
    if (strcasecmp(name, "tab") == 0) return XK_Tab;
    if (strcasecmp(name, "escape") == 0 || strcasecmp(name, "esc") == 0) return XK_Escape;
    if (strcasecmp(name, "pageup") == 0 || strcasecmp(name, "page_up") == 0) return XK_Page_Up;
    if (strcasecmp(name, "pagedown") == 0 || strcasecmp(name, "page_down") == 0) return XK_Page_Down;
    if (strcasecmp(name, "home") == 0) return XK_Home;
    if (strcasecmp(name, "end") == 0) return XK_End;
    if (strcasecmp(name, "left") == 0) return XK_Left;
    if (strcasecmp(name, "right") == 0) return XK_Right;
    if (strcasecmp(name, "up") == 0) return XK_Up;
    if (strcasecmp(name, "down") == 0) return XK_Down;

    KeySym ks = XStringToKeysym(name);
    if (ks != NoSymbol) return ks;

    char buf[64];
    strncpy(buf, name, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    buf[0] = (char)toupper((unsigned char)buf[0]);
    for (size_t i = 1; i < strlen(buf); i++) buf[i] = (char)tolower((unsigned char)buf[i]);
    return XStringToKeysym(buf);
}

static int parse_key_combo(const char *str, unsigned int *out_mods, KeySym *out_ksym) {
    if (!str || !*str || !out_mods || !out_ksym) return 0;
    char buf[128];
    strncpy(buf, str, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    unsigned int mods = 0;
    KeySym ksym = NoSymbol;

    char *saveptr = NULL;
    char *token = strtok_r(buf, "+-", &saveptr);
    while (token) {
        while (*token == ' ' || *token == '\t') token++;
        char *end = token + strlen(token) - 1;
        while (end >= token && (*end == ' ' || *end == '\t')) { *end = '\0'; end--; }

        if (*token) {
            if (strcasecmp(token, "ctrl") == 0 || strcasecmp(token, "control") == 0) {
                mods |= BIND_MOD_CTRL;
            } else if (strcasecmp(token, "shift") == 0) {
                mods |= BIND_MOD_SHIFT;
            } else if (strcasecmp(token, "alt") == 0 || strcasecmp(token, "mod1") == 0 || strcasecmp(token, "meta") == 0) {
                mods |= BIND_MOD_ALT;
            } else if (strcasecmp(token, "super") == 0 || strcasecmp(token, "mod") == 0 ||
                       strcasecmp(token, "mod4") == 0 || strcasecmp(token, "win") == 0 ||
                       strcasecmp(token, "cmd") == 0) {
                mods |= BIND_MOD_SUPER;
            } else if (strcasecmp(token, "mod2") == 0) {
                mods |= BIND_MOD_MOD2;
            } else if (strcasecmp(token, "mod3") == 0) {
                mods |= BIND_MOD_MOD3;
            } else if (strcasecmp(token, "mod5") == 0) {
                mods |= BIND_MOD_MOD5;
            } else {
                KeySym ks = parse_keysym_name(token);
                if (ks != NoSymbol) {
                    ksym = ks;
                }
            }
        }
        token = strtok_r(NULL, "+-", &saveptr);
    }

    if (ksym == NoSymbol) return 0;
    *out_mods = mods;
    *out_ksym = ksym;
    return 1;
}

static void add_or_update_keybinding(unsigned int mods, KeySym ksym, int action) {
    for (int i = 0; i < keybinding_count; i++) {
        if (keybindings[i].mods == mods && keybindings[i].ksym == ksym) {
            if (action == ACTION_NONE) {
                for (int j = i; j < keybinding_count - 1; j++) {
                    keybindings[j] = keybindings[j + 1];
                }
                keybinding_count--;
            } else {
                keybindings[i].action = action;
            }
            return;
        }
    }
    if (keybinding_count < MAX_KEYBINDINGS && action != ACTION_NONE) {
        keybindings[keybinding_count].mods = mods;
        keybindings[keybinding_count].ksym = ksym;
        keybindings[keybinding_count].action = action;
        keybinding_count++;
    }
}

static void clear_keybindings_for_action(int action) {
    int w = 0;
    for (int i = 0; i < keybinding_count; i++) {
        if (keybindings[i].action != action) {
            keybindings[w++] = keybindings[i];
        }
    }
    keybinding_count = w;
}

static void init_default_keybindings(void) {
    keybinding_count = 0;
    add_or_update_keybinding(BIND_MOD_CTRL | BIND_MOD_SHIFT, XK_c, ACTION_COPY);
    add_or_update_keybinding(BIND_MOD_SUPER, XK_c, ACTION_COPY);
    add_or_update_keybinding(BIND_MOD_CTRL, XK_Insert, ACTION_COPY);
    add_or_update_keybinding(BIND_MOD_SUPER, XK_Insert, ACTION_COPY);

    add_or_update_keybinding(BIND_MOD_CTRL | BIND_MOD_SHIFT, XK_v, ACTION_PASTE);
    add_or_update_keybinding(BIND_MOD_SUPER, XK_v, ACTION_PASTE);
    add_or_update_keybinding(BIND_MOD_SHIFT, XK_Insert, ACTION_PASTE);
}

static unsigned int state_to_sym_mods(unsigned int state) {
    unsigned int sym_mods = 0;
    if (state & ControlMask) sym_mods |= BIND_MOD_CTRL;
    if (state & ShiftMask) sym_mods |= BIND_MOD_SHIFT;
    if (state & alt_mod_mask) sym_mods |= BIND_MOD_ALT;
    if (state & super_mod_mask) sym_mods |= BIND_MOD_SUPER;
    if ((state & Mod3Mask) && super_mod_mask != Mod3Mask && alt_mod_mask != Mod3Mask) sym_mods |= BIND_MOD_MOD3;
    if ((state & Mod5Mask) && super_mod_mask != Mod5Mask && alt_mod_mask != Mod5Mask) sym_mods |= BIND_MOD_MOD5;
    return sym_mods;
}

static int match_keybinding_mods(unsigned int sym_mods, KeySym ksym) {
    for (int i = 0; i < keybinding_count; i++) {
        if (keybindings[i].mods == sym_mods) {
            KeySym bks = keybindings[i].ksym;
            if (bks == ksym) return keybindings[i].action;
            if (bks >= XK_a && bks <= XK_z && (ksym == bks || ksym == (bks - XK_a + XK_A))) {
                return keybindings[i].action;
            }
            if (bks >= XK_A && bks <= XK_Z && (ksym == bks || ksym == (bks - XK_A + XK_a))) {
                return keybindings[i].action;
            }
            if ((bks == XK_Insert || bks == XK_KP_Insert) && (ksym == XK_Insert || ksym == XK_KP_Insert)) {
                return keybindings[i].action;
            }
            if ((bks == XK_Return || bks == XK_KP_Enter) && (ksym == XK_Return || ksym == XK_KP_Enter)) {
                return keybindings[i].action;
            }
        }
    }
    return ACTION_NONE;
}

// Used by the test suite (which links main.c directly); the main binary goes
// through match_keybinding_mods via handle_common_key.
__attribute__((unused))
static int match_keybinding(unsigned int state, KeySym ksym) {
    return match_keybinding_mods(state_to_sym_mods(CLEAN_MASK(state)), ksym);
}

static void parse_keybind_line(const char *val) {
    if (!val || !*val) return;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", val);
    char *sep = strchr(buf, '=');
    if (!sep) sep = strchr(buf, ':');
    char *action_str = NULL;
    if (sep) {
        *sep = '\0';
        action_str = sep + 1;
    } else {
        char *sp = strrchr(buf, ' ');
        if (sp) {
            *sp = '\0';
            action_str = sp + 1;
        }
    }
    if (!action_str) return;
    while (*action_str == ' ' || *action_str == '\t') action_str++;
    char *act_end = action_str + strlen(action_str) - 1;
    while (act_end >= action_str && (*act_end == ' ' || *act_end == '\t')) { *act_end = '\0'; act_end--; }

    int act = ACTION_NONE;
    if (strcasecmp(action_str, "copy") == 0 || strcasecmp(action_str, "copy_to_clipboard") == 0) {
        act = ACTION_COPY;
    } else if (strcasecmp(action_str, "paste") == 0 || strcasecmp(action_str, "paste_from_clipboard") == 0) {
        act = ACTION_PASTE;
    } else if (strcasecmp(action_str, "none") == 0 || strcasecmp(action_str, "unbind") == 0 || strcasecmp(action_str, "disabled") == 0) {
        act = ACTION_NONE;
    } else {
        return;
    }

    unsigned int mods = 0;
    KeySym ksym = NoSymbol;
    if (parse_key_combo(buf, &mods, &ksym)) {
        add_or_update_keybinding(mods, ksym, act);
    }
}

static void parse_key_list(const char *val, int action) {
    if (!val) return;
    clear_keybindings_for_action(action);
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", val);
    char *saveptr = NULL;
    char *token = strtok_r(buf, ",", &saveptr);
    while (token) {
        unsigned int mods = 0;
        KeySym ksym = NoSymbol;
        if (parse_key_combo(token, &mods, &ksym)) {
            add_or_update_keybinding(mods, ksym, action);
        }
        token = strtok_r(NULL, ",", &saveptr);
    }
}

// FreeType & Glyph Cache
static FT_Library ft_lib;
static FT_Face ft_face;
static FT_Face ft_face_bold = NULL;
static int fc_inited = 0;  // fontconfig stays up for runtime glyph fallback

#define MAX_FALLBACK_FACES 16
static FT_Face fallback_faces[MAX_FALLBACK_FACES];
static int num_fallback_faces = 0;

#define GLYPH_CACHE_SIZE 8192
typedef struct {
    uint32_t codepoint;
    int width;
    int height;
    int left;
    int top;
    int is_color; // 0 = 8-bit alpha mask, 1 = 32-bit BGRA
    uint8_t is_bold;    // weight of the cached face (prevents bold/normal cross-hits)
    uint32_t last_used; // glyph_tick of last hit/insert, for LRU eviction
    uint8_t *bitmap;
} CachedGlyph;

static CachedGlyph glyph_cache[GLYPH_CACHE_SIZE];

// Flight Recorder & Time Machine
#define MAX_FLIGHT_CHUNKS 4096
// Per-slot ring buffer capacity; must be >= the per-iteration PTY read
// buffers in both event loops so a chunk always fits without reallocating.
#define FLIGHT_CHUNK_CAP 4096

typedef struct {
    uint64_t ts_us;
    uint32_t len;
    char *data;
} FlightChunk;

static FlightChunk flight_log[MAX_FLIGHT_CHUNKS];
static int flight_head = 0;
static int flight_count = 0;
static int flight_total_recorded = 0;
static uint64_t flight_start_us = 0;

static int replay_mode = 0;
static int replay_chunk_idx = 0;
static char hud_message[256] = {0};

static Display *dpy = NULL;
static Window win = 0;
static GC gc = 0;
static XImage *img = NULL;
static Visual *vis = NULL;
static int depth = 0;

static int shm_available = 0;
static XShmSegmentInfo shm_info;
static volatile int shm_error_flag = 0;
static Atom atom_net_wm_icon = 0;

static int shm_error_handler(Display *d, XErrorEvent *e) {
    (void)d; (void)e;
    shm_error_flag = 1;
    return 0;
}

static void destroy_framebuffer(void) {
    if (img) {
        if (shm_available) {
            XSync(dpy, False);
            XShmDetach(dpy, &shm_info);
            shmdt(shm_info.shmaddr);
            shmctl(shm_info.shmid, IPC_RMID, 0);
            img->data = NULL;
            XDestroyImage(img);
            img = NULL;
            pixels = NULL;
            shm_available = 0;
        } else {
            img->data = NULL;
            XDestroyImage(img);
            img = NULL;
            free(pixels);
            pixels = NULL;
        }
    } else if (pixels) {
        free(pixels);
        pixels = NULL;
    }
}

#ifdef USE_WAYLAND
// Runtime backend selection (set in main) + the dirty region render_frame
// hands to the Wayland presenter. Declared ahead of init_framebuffer, the
// first function that branches on the backend.
static int use_wayland = 0;

#endif

static int init_framebuffer(int w, int h) {
    destroy_framebuffer();
    win_w = w;
    win_h = h;

#ifdef USE_WAYLAND
    if (use_wayland) {
        // No X server: pixels[] is a plain heap buffer that wayland_present()
        // copies into the wl_shm presentation buffer. img stays NULL so
        // destroy_framebuffer() just frees it.
        shm_available = 0;
        img = NULL;
        pixels = malloc((size_t)win_w * (size_t)win_h * sizeof(uint32_t));
        if (!pixels) return -1;
        for (size_t i = 0; i < (size_t)win_w * (size_t)win_h; i++) pixels[i] = COLOR_BG;
        return 0;
    }
#endif

    if (XShmQueryExtension(dpy)) {
        memset(&shm_info, 0, sizeof(shm_info));
        shm_info.shmaddr = (char *)-1;
        img = XShmCreateImage(dpy, vis, depth, ZPixmap, NULL, &shm_info, win_w, win_h);
        if (img) {
            size_t size = (size_t)img->bytes_per_line * (size_t)img->height;
            shm_info.shmid = shmget(IPC_PRIVATE, size, IPC_CREAT | 0777);
            if (shm_info.shmid >= 0) {
                shm_info.shmaddr = shmat(shm_info.shmid, 0, 0);
                if (shm_info.shmaddr != (char *)-1) {
                    img->data = shm_info.shmaddr;
                    pixels = (uint32_t *)img->data;
                    shm_info.readOnly = False;

                    shm_error_flag = 0;
                    XErrorHandler old_handler = XSetErrorHandler(shm_error_handler);
                    XShmAttach(dpy, &shm_info);
                    XSync(dpy, False);
                    XSetErrorHandler(old_handler);

                    if (!shm_error_flag) {
                        shmctl(shm_info.shmid, IPC_RMID, 0);
                        shm_available = 1;
                        for (size_t i = 0; i < (size_t)(win_w * win_h); i++) {
                            pixels[i] = COLOR_BG;
                        }
                        return 0;
                    }
                    shmdt(shm_info.shmaddr);
                }
                shmctl(shm_info.shmid, IPC_RMID, 0);
            }
            img->data = NULL;
            XDestroyImage(img);
            img = NULL;
        }
    }

    shm_available = 0;
    pixels = malloc(win_w * win_h * sizeof(uint32_t));
    if (!pixels) return -1;
    for (size_t i = 0; i < (size_t)(win_w * win_h); i++) {
        pixels[i] = COLOR_BG;
    }
    img = XCreateImage(dpy, vis, depth, ZPixmap, 0, (char *)pixels, win_w, win_h, 32, 0);
    if (!img) {
        free(pixels);
        pixels = NULL;
        return -1;
    }
    return 0;
}

static void blit_subimage(int src_x, int src_y, int dst_x, int dst_y, unsigned int w, unsigned int h) {
    if (!img || w == 0 || h == 0) return;
    if (shm_available) {
        XShmPutImage(dpy, win, gc, img, src_x, src_y, dst_x, dst_y, w, h, False);
    } else {
        XPutImage(dpy, win, gc, img, src_x, src_y, dst_x, dst_y, w, h);
    }
}

static void setup_window_icon(Display *d, Window w) {
    if (!atom_net_wm_icon) atom_net_wm_icon = XInternAtom(d, "_NET_WM_ICON", False);
    const int count16 = 16 * 16;
    const int count32 = 32 * 32;
    const int total = 2 + count16 + 2 + count32;
    unsigned long *data = calloc(total, sizeof(unsigned long));
    if (!data) return;

    const unsigned long C_TRANS = 0x00000000;
    const unsigned long C_BORDER = 0xFF4C566A;
    const unsigned long C_TITLEBG = 0xFF3B4252;
    const unsigned long C_BG = 0xFF2E3440;
    const unsigned long C_DOT_R = 0xFFBF616A;
    const unsigned long C_DOT_Y = 0xFFEBCB8B;
    const unsigned long C_DOT_G = 0xFFA3BE8C;
    const unsigned long C_PROMPT = 0xFF88C0D0;
    const unsigned long C_CURSOR = 0xFFFFFFFF;

    // 16x16 icon
    data[0] = 16;
    data[1] = 16;
    unsigned long *p16 = &data[2];
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            unsigned long c = C_BG;
            if ((y == 0 && (x == 0 || x == 15)) || (y == 15 && (x == 0 || x == 15))) {
                c = C_TRANS;
            } else if (y == 0 || y == 15 || x == 0 || x == 15) {
                c = C_BORDER;
            } else if (y == 1 || y == 2) {
                c = C_TITLEBG;
                if (y == 1) {
                    if (x == 2) c = C_DOT_R;
                    else if (x == 4) c = C_DOT_Y;
                    else if (x == 6) c = C_DOT_G;
                }
            } else if (y == 3) {
                c = C_BORDER;
            }
            p16[y * 16 + x] = c;
        }
    }
    p16[5 * 16 + 3] = C_PROMPT; p16[5 * 16 + 4] = C_PROMPT;
    p16[6 * 16 + 4] = C_PROMPT; p16[6 * 16 + 5] = C_PROMPT;
    p16[7 * 16 + 5] = C_PROMPT; p16[7 * 16 + 6] = C_PROMPT;
    p16[8 * 16 + 5] = C_PROMPT; p16[8 * 16 + 6] = C_PROMPT;
    p16[9 * 16 + 4] = C_PROMPT; p16[9 * 16 + 5] = C_PROMPT;
    p16[10 * 16 + 3] = C_PROMPT; p16[10 * 16 + 4] = C_PROMPT;
    for (int cx = 8; cx <= 12; cx++) {
        p16[10 * 16 + cx] = C_CURSOR;
        p16[11 * 16 + cx] = C_CURSOR;
    }

    // 32x32 icon
    int off32 = 2 + count16;
    data[off32] = 32;
    data[off32 + 1] = 32;
    unsigned long *p32 = &data[off32 + 2];
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            unsigned long c = C_BG;
            int corner = ((y < 2 && (x < 2 || x >= 30)) || (y >= 30 && (x < 2 || x >= 30)));
            if (corner) {
                c = C_TRANS;
            } else if (y == 0 || y == 31 || x == 0 || x == 31 || y == 1 || y == 30 || x == 1 || x == 30) {
                c = C_BORDER;
            } else if (y >= 2 && y <= 6) {
                c = C_TITLEBG;
                if (y >= 3 && y <= 5) {
                    if (x >= 4 && x <= 6) c = C_DOT_R;
                    else if (x >= 8 && x <= 10) c = C_DOT_Y;
                    else if (x >= 12 && x <= 14) c = C_DOT_G;
                }
            } else if (y == 7) {
                c = C_BORDER;
            }
            p32[y * 32 + x] = c;
        }
    }
    for (int i = 0; i < 4; i++) {
        int py_top = 11 + i * 2;
        int py_bot = 23 - i * 2;
        int px = 5 + i * 2;
        for (int dy = 0; dy < 2; dy++) {
            for (int dx = 0; dx < 2; dx++) {
                p32[(py_top + dy) * 32 + (px + dx)] = C_PROMPT;
                p32[(py_bot - dy) * 32 + (px + dx)] = C_PROMPT;
            }
        }
    }
    for (int cy = 22; cy <= 24; cy++) {
        for (int cx = 16; cx <= 24; cx++) {
            p32[cy * 32 + cx] = C_CURSOR;
        }
    }

    XChangeProperty(d, w, atom_net_wm_icon, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)data, total);
    free(data);
}

static uint64_t get_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + ts.tv_nsec / 1000ULL;
}

static void scale_bgra_box(const uint8_t *src, int sw, int sh, int spitch,
                           uint8_t *dst, int dw, int dh) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    for (int dy = 0; dy < dh; dy++) {
        int sy0 = (dy * sh) / dh;
        int sy1 = ((dy + 1) * sh) / dh;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        uint32_t *dst_row = (uint32_t *)(dst + dy * dw * 4);
        for (int dx = 0; dx < dw; dx++) {
            int sx0 = (dx * sw) / dw;
            int sx1 = ((dx + 1) * sw) / dw;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            uint32_t r = 0, g = 0, b = 0, a = 0, count = 0;
            for (int sy = sy0; sy < sy1 && sy < sh; sy++) {
                const uint32_t *srow = (const uint32_t *)(src + sy * spitch);
                for (int sx = sx0; sx < sx1 && sx < sw; sx++) {
                    uint32_t px = srow[sx];
                    b += (px & 0xFF);
                    g += ((px >> 8) & 0xFF);
                    r += ((px >> 16) & 0xFF);
                    a += ((px >> 24) & 0xFF);
                    count++;
                }
            }
            if (count > 0) {
                b /= count; g /= count; r /= count; a /= count;
            }
            dst_row[dx] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

static void clear_glyph_cache(void) {
    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        if (glyph_cache[i].bitmap) {
            free(glyph_cache[i].bitmap);
            glyph_cache[i].bitmap = NULL;
        }
        glyph_cache[i].codepoint = 0;
        glyph_cache[i].is_color = 0;
        glyph_cache[i].is_bold = 0;
        glyph_cache[i].last_used = 0;
    }
}

// Blit an 8-bit-alpha glyph bitmap at (gx, gy), gamma-corrected against the
// existing pixels, tinted with foreground color fg.
static void blit_glyph_alpha(const uint8_t *bitmap, int w, int h, int gx, int gy, uint32_t fg) {
    uint32_t fr = (fg >> 16) & 0xFF;
    uint32_t fg_val = (fg >> 8) & 0xFF;
    uint32_t fb = fg & 0xFF;
    for (int row = 0; row < h; row++) {
        int py = gy + row;
        if (py < 0 || py >= win_h) continue;
        const uint8_t *src_row = &bitmap[(size_t)row * w];
        uint32_t *dst_row = &pixels[(size_t)py * win_w];
        for (int col = 0; col < w; col++) {
            int px = gx + col;
            if (px < 0 || px >= win_w) continue;
            uint32_t alpha = src_row[col];
            if (alpha == 0) continue;
            if (alpha == 255) {
                dst_row[px] = fg;
            } else {
                uint32_t orig = dst_row[px];
                uint32_t obr = (orig >> 16) & 0xFF;
                uint32_t obg = (orig >> 8) & 0xFF;
                uint32_t obb = orig & 0xFF;
                uint32_t lin_r = ((uint32_t)srgb_to_linear_lut[fr] * alpha + (uint32_t)srgb_to_linear_lut[obr] * (255 - alpha)) / 255;
                uint32_t lin_g = ((uint32_t)srgb_to_linear_lut[fg_val] * alpha + (uint32_t)srgb_to_linear_lut[obg] * (255 - alpha)) / 255;
                uint32_t lin_b = ((uint32_t)srgb_to_linear_lut[fb] * alpha + (uint32_t)srgb_to_linear_lut[obb] * (255 - alpha)) / 255;
                dst_row[px] = ((uint32_t)linear_to_srgb_lut[lin_r] << 16) | ((uint32_t)linear_to_srgb_lut[lin_g] << 8) | (uint32_t)linear_to_srgb_lut[lin_b];
            }
        }
    }
}


#ifdef USE_WAYLAND
static void wayland_set_title(const char *title);  // implemented by the Wayland backend
#endif

static void set_window_title(const char *title) {
    if (!title) title = "Goatty";
#ifdef USE_WAYLAND
    if (use_wayland) {
        wayland_set_title(title);
        return;
    }
#endif
    if (!dpy || !win) return;

    XStoreName(dpy, win, title);
    XSetIconName(dpy, win, title);

    if (!atom_net_wm_name) atom_net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    if (!atom_net_wm_icon_name) atom_net_wm_icon_name = XInternAtom(dpy, "_NET_WM_ICON_NAME", False);
    if (!atom_utf8) atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);

    int len = (int)strlen(title);
    XChangeProperty(dpy, win, atom_net_wm_name, atom_utf8, 8, PropModeReplace,
                    (const unsigned char *)title, len);
    XChangeProperty(dpy, win, atom_net_wm_icon_name, atom_utf8, 8, PropModeReplace,
                    (const unsigned char *)title, len);
}

// FreeType load flags honoring the configured hinting mode. Hinted glyphs
// snap box-drawing lines to the pixel grid, killing the seams between cells.
static int term_load_flags(void) {
    int flags = FT_LOAD_RENDER;
    if (hinting_mode == 0) flags |= FT_LOAD_NO_HINTING;
    else if (hinting_mode == 1) flags |= FT_LOAD_TARGET_LIGHT;
    else flags |= FT_LOAD_TARGET_NORMAL;
    return flags;
}

// LRU bookkeeping for the glyph cache: glyph_tick is bumped on every lookup
// and each entry records the tick of its last hit/insert. Eviction scans a
// small window around a rotating hand, so a saturated table costs O(64)
// instead of silently dropping glyphs (the old behavior returned NULL once
// 16 probe slots were occupied, which made glyphs vanish under Nerd Font /
// CJK load and forced synchronous FreeType work mid-frame).
#define GLYPH_PROBE_WINDOW 16
static uint32_t glyph_tick = 0;
static int glyph_evict_hand = 0;

static int evict_glyph_slot(void) {
    int best = -1;
    uint32_t best_age = 0;
    for (int i = 0; i < 64; i++) {
        int s = (glyph_evict_hand + i) % GLYPH_CACHE_SIZE;
        if (glyph_cache[s].codepoint == 0) continue;
        if (best < 0 || glyph_cache[s].last_used < best_age) {
            best = s;
            best_age = glyph_cache[s].last_used;
        }
    }
    if (best < 0) return -1;   // nothing occupied: unreachable from get_glyph
    free(glyph_cache[best].bitmap);
    glyph_cache[best].bitmap = NULL;
    glyph_cache[best].codepoint = 0;
    glyph_evict_hand = (best + 1) % GLYPH_CACHE_SIZE;
    return best;
}

static CachedGlyph *get_glyph(uint32_t cp, int bold) {
    if (cp == 0 || cp == ' ' || !ft_face) return NULL;
    // Use bold face if available and requested
    FT_Face primary_face = (bold && ft_face_bold) ? ft_face_bold : ft_face;
    uint32_t hash = (cp ^ (cp >> 16)) * 0x45D9F3B ^ (bold ? 0x80000000 : 0);
    uint32_t idx = hash % GLYPH_CACHE_SIZE;
    glyph_tick++;

    // Probe for a cached hit or a free slot. The weight must be part of the
    // match: bold and normal variants of one codepoint can land in each
    // other's probe window, so comparing only the codepoint could hand a
    // Bold bitmap to normal text (or vice versa).
    uint32_t slot = idx;
    int have_slot = 0;
    for (int i = 0; i < GLYPH_PROBE_WINDOW && !have_slot; i++) {
        uint32_t probe = (idx + i) % GLYPH_CACHE_SIZE;
        if (glyph_cache[probe].codepoint == cp && glyph_cache[probe].is_bold == (bold ? 1 : 0)) {
            glyph_cache[probe].last_used = glyph_tick;
            return &glyph_cache[probe];
        }
        if (glyph_cache[probe].codepoint == 0) { slot = probe; have_slot = 1; }
    }
    if (!have_slot) {
        int victim = evict_glyph_slot();
        if (victim < 0) return NULL;
        slot = (uint32_t)victim;
    }
    {
            FT_UInt g_idx = FT_Get_Char_Index(primary_face, cp);
            FT_Face target_face = primary_face;

            if (g_idx == 0) {
                for (int f = 0; f < num_fallback_faces; f++) {
                    g_idx = FT_Get_Char_Index(fallback_faces[f], cp);
                    if (g_idx != 0) {
                        target_face = fallback_faces[f];
                        break;
                    }
                }
            }

            if (g_idx == 0 && num_fallback_faces < MAX_FALLBACK_FACES) {
                FcPattern *pat = FcPatternCreate();
                if (pat) {
                    FcCharSet *cs = FcCharSetCreate();
                    if (cs) {
                        FcCharSetAddChar(cs, cp);
                        FcPatternAddCharSet(pat, FC_CHARSET, cs);
                        FcConfigSubstitute(NULL, pat, FcMatchPattern);
                        FcDefaultSubstitute(pat);
                        FcResult res;
                        FcPattern *match = FcFontMatch(NULL, pat, &res);
                        if (match) {
                            FcChar8 *file = NULL;
                            int f_idx = 0;
                            if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file) {
                                FcPatternGetInteger(match, FC_INDEX, 0, &f_idx);
                                FT_Face new_face = NULL;
                                if (FT_New_Face(ft_lib, (const char *)file, f_idx, &new_face) == 0) {
                                    if (FT_IS_SCALABLE(new_face)) {
                                        set_face_font_size(new_face, font_pt);
                                    } else if (new_face->num_fixed_sizes > 0) {
                                        FT_Select_Size(new_face, 0);
                                    }
                                    fallback_faces[num_fallback_faces++] = new_face;
                                    target_face = new_face;
                                    g_idx = FT_Get_Char_Index(new_face, cp);
                                }
                            }
                            FcPatternDestroy(match);
                        }
                        FcCharSetDestroy(cs);
                    }
                    FcPatternDestroy(pat);
                }
            }

            if (g_idx == 0) {
                return NULL;
            }

            int load_flags = term_load_flags();
            if (!FT_IS_SCALABLE(target_face) || target_face->num_fixed_sizes > 0) {
                load_flags |= FT_LOAD_COLOR;
            }
            if (FT_Load_Glyph(target_face, g_idx, load_flags) != 0) {
                return NULL;
            }

            FT_GlyphSlot g = target_face->glyph;
            glyph_cache[slot].codepoint = cp;

            if (g->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) {
                int max_w = char_w * 2;
                int max_h = char_h;
                int sw = g->bitmap.width;
                int sh = g->bitmap.rows;
                int dw = max_w - 2;
                int dh = max_h - 2;
                if (dw <= 0) dw = max_w;
                if (dh <= 0) dh = max_h;
                if (sw > 0 && sh > 0) {
                    if (dw * sh > dh * sw) {
                        dw = (dh * sw) / sh;
                    } else {
                        dh = (dw * sh) / sw;
                    }
                }
                if (dw <= 0) dw = 1;
                if (dh <= 0) dh = 1;

                uint8_t *scaled = malloc((size_t)dw * dh * 4);
                if (!scaled) return NULL;
                scale_bgra_box(g->bitmap.buffer, sw, sh, g->bitmap.pitch, scaled, dw, dh);

                glyph_cache[slot].width = dw;
                glyph_cache[slot].height = dh;
                glyph_cache[slot].left = (max_w - dw) / 2;
                glyph_cache[slot].top = ascender_px - (max_h - dh) / 2;
                glyph_cache[slot].is_color = 1;
                glyph_cache[slot].bitmap = scaled;
            } else {
                glyph_cache[slot].width = g->bitmap.width;
                glyph_cache[slot].height = g->bitmap.rows;
                glyph_cache[slot].left = g->bitmap_left;
                glyph_cache[slot].top = g->bitmap_top;
                glyph_cache[slot].is_color = 0;

                size_t sz = (size_t)g->bitmap.width * g->bitmap.rows;
                if (sz > 0) {
                    glyph_cache[slot].bitmap = malloc(sz);
                    if (!glyph_cache[slot].bitmap) return NULL;
                    memcpy(glyph_cache[slot].bitmap, g->bitmap.buffer, sz);
                } else {
                    glyph_cache[slot].bitmap = NULL;
                }
            }
            glyph_cache[slot].is_bold = bold ? 1 : 0;
            glyph_cache[slot].last_used = glyph_tick;
            return &glyph_cache[slot];
    }
}

static uint32_t get_256_color(uint8_t idx) {
    if (idx < 16) return ansi_palette[idx];
    if (idx < 232) {
        idx -= 16;
        uint8_t r = idx / 36;
        uint8_t g = (idx / 6) % 6;
        uint8_t b = idx % 6;
        uint32_t cr = r ? (r * 40 + 55) : 0;
        uint32_t cg = g ? (g * 40 + 55) : 0;
        uint32_t cb = b ? (b * 40 + 55) : 0;
        return (cr << 16) | (cg << 8) | cb;
    }
    uint32_t gray = (idx - 232) * 10 + 8;
    return (gray << 16) | (gray << 8) | gray;
}

static void term_init(Terminal *t, int c, int r) {
    init_gamma_lut();
    memset(t, 0, sizeof(Terminal));
    t->cols = c;
    t->rows = r;
    t->top_margin = 0;
    t->bottom_margin = r - 1;
    t->primary_grid = calloc(c * r, sizeof(Cell));
    t->alt_grid = calloc(c * r, sizeof(Cell));
    t->prompt_kind = calloc(r, 1);
    if (!t->primary_grid || !t->alt_grid || !t->prompt_kind) {
        free(t->primary_grid);
        free(t->alt_grid);
        free(t->prompt_kind);
        t->primary_grid = NULL;
        t->alt_grid = NULL;
        t->prompt_kind = NULL;
        t->grid = NULL;
        return;
    }
    for (int i = 0; i < c * r; i++) {
        t->primary_grid[i] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
        t->alt_grid[i] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }
    t->is_alt_screen = 0;
    t->grid = t->primary_grid;
    t->cursor_x = 0;
    t->cursor_y = 0;
    t->saved_cursor_x = 0;
    t->saved_cursor_y = 0;
    t->cursor_visible = 1;
    t->cur_fg = COLOR_FG;
    t->cur_bg = COLOR_BG;
    t->cur_flags = 0;
    t->state = STATE_NORMAL;
    t->utf8_remain = 0;
    t->kbd_flags = t->kbd_flags_main;
}

// --- Kitty keyboard protocol: flag stack state (per screen, like kitty) ---

static uint8_t *kbd_stack(Terminal *t) {
    return t->kbd_flags ? t->kbd_flags : (uint8_t *)t->kbd_flags_main;
}

static unsigned int kbd_current_flags(const Terminal *t) {
    const uint8_t *stack = kbd_stack((Terminal *)t);
    for (int i = KBD_FLAG_STACK_SIZE - 1; i >= 0; i--) {
        if (stack[i] & 0x80) return stack[i] & 0x7f;
    }
    return 0;
}

static void kbd_set_flags(Terminal *t, uint32_t val, int mode) {
    uint8_t *stack = kbd_stack(t);
    int idx = 0;
    for (int i = KBD_FLAG_STACK_SIZE - 1; i >= 0; i--) {
        if (stack[i] & 0x80) { idx = i; break; }
    }
    uint8_t q = (uint8_t)(val & KBD_SUPPORTED_FLAGS);
    if (mode == 1) stack[idx] = q;
    else if (mode == 2) stack[idx] |= q;
    else if (mode == 3) stack[idx] = (uint8_t)(stack[idx] & (unsigned)~q);
    stack[idx] = (uint8_t)(stack[idx] | 0x80);
}

static void kbd_push_flags(Terminal *t, uint32_t val) {
    uint8_t *stack = kbd_stack(t);
    uint8_t q = (uint8_t)(val & KBD_SUPPORTED_FLAGS);
    int cur = 0;
    for (int i = KBD_FLAG_STACK_SIZE - 1; i >= 0; i--) {
        if (stack[i] & 0x80) { cur = i; break; }
    }
    if (cur == KBD_FLAG_STACK_SIZE - 1) {
        memmove(stack, stack + 1, (KBD_FLAG_STACK_SIZE - 1) * sizeof(uint8_t));
    } else {
        stack[cur] = (uint8_t)(stack[cur] | 0x80);
        cur++;
    }
    stack[cur] = (uint8_t)(0x80 | q);
}

static void kbd_pop_flags(Terminal *t, int num) {
    uint8_t *stack = kbd_stack(t);
    for (int i = KBD_FLAG_STACK_SIZE - 1; num > 0 && i >= 0; i--) {
        if (stack[i] & 0x80) {
            num--;
            stack[i] = 0;
        }
    }
}

static void term_scroll_up_internal(Terminal *t, int n, int is_live) {
    int top = t->top_margin;
    int bot = t->bottom_margin;
    if (top < 0 || bot >= t->rows || top >= bot) {
        top = 0;
        bot = t->rows - 1;
    }
    if (n > bot - top + 1) n = bot - top + 1;
    if (n <= 0) return;

    if (top == 0 && bot == t->rows - 1 && is_live && !t->is_alt_screen) {
        for (int step = 0; step < n; step++) {
            if (history[hist_head] == NULL || hist_cols[hist_head] != t->cols) {
                Cell *new_line = realloc(history[hist_head], (size_t)t->cols * sizeof(Cell));
                if (!new_line) continue;
                history[hist_head] = new_line;
                hist_cols[hist_head] = t->cols;
            }
            memcpy(history[hist_head], &t->grid[step * t->cols], (size_t)t->cols * sizeof(Cell));
            hist_head = (hist_head + 1) % hist_max;
            if (hist_count < hist_max) hist_count++;
        }
    }

    int lines_to_shift = (bot - top + 1) - n;
    if (lines_to_shift > 0) {
        memmove(&t->grid[top * t->cols], &t->grid[(top + n) * t->cols], (size_t)lines_to_shift * t->cols * sizeof(Cell));
        if (t->prompt_kind) memmove(&t->prompt_kind[top], &t->prompt_kind[top + n], (size_t)lines_to_shift);
    }
    for (int r = bot - n + 1; r <= bot; r++) {
        for (int c = 0; c < t->cols; c++) {
            t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
        }
        if (t->prompt_kind) t->prompt_kind[r] = PK_NONE;
        if (is_live) mark_line_dirty(r, t->rows);
    }
    if (is_live) dirty_all = 1;
}

static void term_scroll_down_internal(Terminal *t, int n, int is_live) {
    int top = t->top_margin;
    int bot = t->bottom_margin;
    if (top < 0 || bot >= t->rows || top >= bot) {
        top = 0;
        bot = t->rows - 1;
    }
    if (n > bot - top + 1) n = bot - top + 1;
    if (n <= 0) return;

    int lines_to_shift = (bot - top + 1) - n;
    if (lines_to_shift > 0) {
        memmove(&t->grid[(top + n) * t->cols], &t->grid[top * t->cols], (size_t)lines_to_shift * t->cols * sizeof(Cell));
        if (t->prompt_kind) memmove(&t->prompt_kind[top + n], &t->prompt_kind[top], (size_t)lines_to_shift);
    }
    for (int r = top; r < top + n; r++) {
        for (int c = 0; c < t->cols; c++) {
            t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
        }
        if (t->prompt_kind) t->prompt_kind[r] = PK_NONE;
        if (is_live) mark_line_dirty(r, t->rows);
    }
    if (is_live) dirty_all = 1;
}


static void term_linefeed_internal(Terminal *t, int is_live) {
    // LF clears the deferred-wrap state (foot terminal.c:term_linefeed, matched
    // by kitty): a char written right after a full-width line + LF lands in the
    // margin cell of the new line, not at col 0.
    t->wrap_pending = 0;
    int top = (t->top_margin >= 0 && t->top_margin < t->rows) ? t->top_margin : 0;
    int bot = (t->bottom_margin > top && t->bottom_margin < t->rows) ? t->bottom_margin : t->rows - 1;
    if (t->cursor_y == bot) {
        term_scroll_up_internal(t, 1, is_live);
    } else if (t->cursor_y < t->rows - 1) {
        t->cursor_y++;
        if (is_live) mark_line_dirty(t->cursor_y, t->rows);
    }
}

static void handle_sgr_internal(Terminal *t) {
    if (!t->csi_has_param && t->csi_nparams == 0) {
        t->cur_fg = COLOR_FG;
        t->cur_bg = COLOR_BG;
        t->cur_flags = 0;
        return;
    }

    int count = t->csi_has_param ? t->csi_nparams + 1 : 0;
    for (int i = 0; i < count; i++) {
        int p = t->csi_params[i];
        if (p == 0) {
            t->cur_fg = COLOR_FG;
            t->cur_bg = COLOR_BG;
            t->cur_flags = 0;
        } else if (p == 1) {
            t->cur_flags |= FLAG_BOLD;
        } else if (p == 4) {
            t->cur_flags |= FLAG_UNDERLINE;
        } else if (p == 7) {
            t->cur_flags |= FLAG_INVERSE;
        } else if (p == 22) {
            t->cur_flags &= ~FLAG_BOLD;
        } else if (p == 24) {
            t->cur_flags &= ~FLAG_UNDERLINE;
        } else if (p == 27) {
            t->cur_flags &= ~FLAG_INVERSE;
        } else if (p >= 30 && p <= 37) {
            t->cur_fg = ansi_palette[p - 30];
        } else if (p == 38) {
            if (i + 2 < count && t->csi_params[i + 1] == 5) {
                t->cur_fg = get_256_color(t->csi_params[i + 2] & 0xFF);
                i += 2;
            } else if (i + 4 < count && t->csi_params[i + 1] == 2) {
                uint32_t r = t->csi_params[i + 2] & 0xFF;
                uint32_t g = t->csi_params[i + 3] & 0xFF;
                uint32_t b = t->csi_params[i + 4] & 0xFF;
                t->cur_fg = (r << 16) | (g << 8) | b;
                i += 4;
            }
        } else if (p == 39) {
            t->cur_fg = COLOR_FG;
        } else if (p >= 40 && p <= 47) {
            t->cur_bg = ansi_palette[p - 40];
        } else if (p == 48) {
            if (i + 2 < count && t->csi_params[i + 1] == 5) {
                t->cur_bg = get_256_color(t->csi_params[i + 2] & 0xFF);
                i += 2;
            } else if (i + 4 < count && t->csi_params[i + 1] == 2) {
                uint32_t r = t->csi_params[i + 2] & 0xFF;
                uint32_t g = t->csi_params[i + 3] & 0xFF;
                uint32_t b = t->csi_params[i + 4] & 0xFF;
                t->cur_bg = (r << 16) | (g << 8) | b;
                i += 4;
            }
        } else if (p == 49) {
            t->cur_bg = COLOR_BG;
        } else if (p >= 90 && p <= 97) {
            t->cur_fg = ansi_palette[(p - 90) + 8];
        } else if (p >= 100 && p <= 107) {
            t->cur_bg = ansi_palette[(p - 100) + 8];
        }
    }
}

// DECRQM state report for a private mode: 1 = set, 2 = reset, 0 = not
// recognized. Apps (xui/a1, tmux, neovim…) probe modes such as synchronized
// output with CSI ? Pd $ p and only enable features when the terminal answers;
// silence makes them fall back to "unsupported" and render non-atomically.
static int decrqm_mode_state(const Terminal *t, int mode) {
    switch (mode) {
    case 2026: return in_sync_update ? 1 : 2;
    case 25:   return t->cursor_visible ? 1 : 2;
    case 47: case 1047: case 1049: return t->is_alt_screen ? 1 : 2;
    case MOUSE_MODE_NORMAL: case MOUSE_MODE_BUTTON_EVENT: case MOUSE_MODE_ANY_EVENT:
        return mouse_mode == mode ? 1 : 2;
    case 1004: return focus_tracking ? 1 : 2;
    case 1006: return mouse_sgr ? 1 : 2;
    case 2004: return bracketed_paste ? 1 : 2;
    case 1:    return app_cursor_keys ? 1 : 2;
    default:   return 0;
    }
}

static void handle_csi_internal(Terminal *t, unsigned char final_char, int is_live) {
    int p1 = t->csi_has_param ? t->csi_params[0] : 0;
    int p2 = (t->csi_nparams >= 1) ? t->csi_params[1] : 0;

    switch (final_char) {
        case '@': {
            int n = (p1 > 0) ? p1 : 1;
            if (n > t->cols - t->cursor_x) n = t->cols - t->cursor_x;
            if (n > 0) {
                int row_start = t->cursor_y * t->cols;
                memmove(&t->grid[row_start + t->cursor_x + n],
                        &t->grid[row_start + t->cursor_x],
                        (size_t)(t->cols - t->cursor_x - n) * sizeof(Cell));
                for (int c = 0; c < n; c++) {
                    t->grid[row_start + t->cursor_x + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                }
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            }
            break;
        }
        case 'P': {
            int n = (p1 > 0) ? p1 : 1;
            if (n > t->cols - t->cursor_x) n = t->cols - t->cursor_x;
            if (n > 0) {
                int row_start = t->cursor_y * t->cols;
                memmove(&t->grid[row_start + t->cursor_x],
                        &t->grid[row_start + t->cursor_x + n],
                        (size_t)(t->cols - t->cursor_x - n) * sizeof(Cell));
                for (int c = t->cols - n; c < t->cols; c++) {
                    t->grid[row_start + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                }
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            }
            break;
        }
        case 'X': {
            int n = (p1 > 0) ? p1 : 1;
            if (n > t->cols - t->cursor_x) n = t->cols - t->cursor_x;
            int row_start = t->cursor_y * t->cols;
            for (int c = 0; c < n; c++) {
                t->grid[row_start + t->cursor_x + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
            }
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'L': {
            if (t->cursor_y < t->top_margin || t->cursor_y > t->bottom_margin) break;
            int n = (p1 > 0) ? p1 : 1;
            if (n > t->bottom_margin - t->cursor_y + 1) n = t->bottom_margin - t->cursor_y + 1;
            if (n > 0) {
                memmove(&t->grid[(t->cursor_y + n) * t->cols],
                        &t->grid[t->cursor_y * t->cols],
                        (size_t)(t->bottom_margin - t->cursor_y + 1 - n) * t->cols * sizeof(Cell));
                for (int r = t->cursor_y; r < t->cursor_y + n; r++) {
                    for (int c = 0; c < t->cols; c++) {
                        t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    }
                }
                if (is_live) dirty_all = 1;
            }
            break;
        }
        case 'M': {
            if (t->cursor_y < t->top_margin || t->cursor_y > t->bottom_margin) break;
            int n = (p1 > 0) ? p1 : 1;
            if (n > t->bottom_margin - t->cursor_y + 1) n = t->bottom_margin - t->cursor_y + 1;
            if (n > 0) {
                memmove(&t->grid[t->cursor_y * t->cols],
                        &t->grid[(t->cursor_y + n) * t->cols],
                        (size_t)(t->bottom_margin - t->cursor_y + 1 - n) * t->cols * sizeof(Cell));
                for (int r = t->bottom_margin - n + 1; r <= t->bottom_margin; r++) {
                    for (int c = 0; c < t->cols; c++) {
                        t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    }
                }
                if (is_live) dirty_all = 1;
            }
            break;
        }
        case 'H':
        case 'f': {
            int r = (p1 > 0) ? p1 - 1 : 0;
            int c = (p2 > 0) ? p2 - 1 : 0;
            t->cursor_y = (r < t->rows) ? r : t->rows - 1;
            t->cursor_x = (c < t->cols) ? c : t->cols - 1;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'A': {
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_y = (t->cursor_y >= n) ? t->cursor_y - n : 0;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'B': {
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_y = (t->cursor_y + n < t->rows) ? t->cursor_y + n : t->rows - 1;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'C': {
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_x = (t->cursor_x + n < t->cols) ? t->cursor_x + n : t->cols - 1;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'D': {
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_x = (t->cursor_x >= n) ? t->cursor_x - n : 0;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'E': {  // CNL: cursor to beginning of the line n lines below
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_y = (t->cursor_y + n < t->rows) ? t->cursor_y + n : t->rows - 1;
            t->cursor_x = 0;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'F': {  // CPL: cursor to beginning of the line n lines above
            int n = (p1 > 0) ? p1 : 1;
            t->cursor_y = (t->cursor_y >= n) ? t->cursor_y - n : 0;
            t->cursor_x = 0;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'G': {
            int c = (p1 > 0) ? p1 - 1 : 0;
            t->cursor_x = (c < t->cols) ? c : t->cols - 1;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'd': {
            int r = (p1 > 0) ? p1 - 1 : 0;
            t->cursor_y = (r < t->rows) ? r : t->rows - 1;
            t->wrap_pending = 0;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'J': {
            if (p1 == 0) {
                for (int c = t->cursor_x; c < t->cols; c++) t->grid[t->cursor_y * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                for (int r = t->cursor_y + 1; r < t->rows; r++) {
                    for (int c = 0; c < t->cols; c++) t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    if (is_live) mark_line_dirty(r, t->rows);
                }
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            } else if (p1 == 1) {
                for (int r = 0; r < t->cursor_y; r++) {
                    for (int c = 0; c < t->cols; c++) t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    if (is_live) mark_line_dirty(r, t->rows);
                }
                for (int c = 0; c <= t->cursor_x && c < t->cols; c++) t->grid[t->cursor_y * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            } else if (p1 == 2) {
                for (int r = 0; r < t->rows; r++) {
                    for (int c = 0; c < t->cols; c++) t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                }
                if (is_live) dirty_all = 1;
            } else if (p1 == 3) {
                for (int r = 0; r < t->rows; r++) {
                    for (int c = 0; c < t->cols; c++) t->grid[r * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                }
                if (is_live) {
                    for (int i = 0; i < hist_max; i++) {
                        if (history[i]) { free(history[i]); history[i] = NULL; }
                        hist_cols[i] = 0;
                    }
                    hist_head = 0;
                    hist_count = 0;
                    scroll_offset = 0;
                    dirty_all = 1;
                }
            }
            break;
        }
        case 'K': {
            if (p1 == 0) {
                for (int c = t->cursor_x; c < t->cols; c++) t->grid[t->cursor_y * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
            } else if (p1 == 1) {
                for (int c = 0; c <= t->cursor_x && c < t->cols; c++) t->grid[t->cursor_y * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
            } else if (p1 == 2) {
                for (int c = 0; c < t->cols; c++) t->grid[t->cursor_y * t->cols + c] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
            }
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        }
        case 'h': {
            int count = t->csi_has_param ? t->csi_nparams + 1 : 0;
            for (int i = 0; i < count; i++) {
                int p = t->csi_params[i];
                if (t->csi_private) {
                    if (p == 1049) {
                        t->saved_cursor_x = t->cursor_x;
                        t->saved_cursor_y = t->cursor_y;
                        if (!t->is_alt_screen) {
                            t->is_alt_screen = 1;
                            t->grid = t->alt_grid;
                            t->kbd_flags = t->kbd_flags_alt;
                        }
                        for (int j = 0; j < t->cols * t->rows; j++) {
                            t->alt_grid[j] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                        }
                        t->cursor_x = 0;
                        t->cursor_y = 0;
                        if (is_live) {
                            scroll_offset = 0;
                            dirty_all = 1;
                        }
                    } else if (p == 1048) {
                        t->saved_cursor_x = t->cursor_x;
                        t->saved_cursor_y = t->cursor_y;
                    } else if (p == 1047 || p == 47) {
                        if (!t->is_alt_screen) {
                            t->is_alt_screen = 1;
                            t->grid = t->alt_grid;
                            t->kbd_flags = t->kbd_flags_alt;
                        }
                        if (is_live) {
                            scroll_offset = 0;
                            dirty_all = 1;
                        }
                    } else if (p == 2026) {
                        in_sync_update = 1;
                        sync_update_start_us = get_time_us();
                    } else if (p == 1) {
                        app_cursor_keys = 1;
                    } else if (p == 8) {
                        decarm_mode = 1;
                    } else if (p == 25) {
                        t->cursor_visible = 1;
                        if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                    } else if (p == MOUSE_MODE_NORMAL || p == MOUSE_MODE_BUTTON_EVENT || p == MOUSE_MODE_ANY_EVENT) {
                        mouse_mode = p;
                    } else if (p == 1006) {
                        mouse_sgr = 1;
                    } else if (p == 1004) {
                        focus_tracking = 1;
                    } else if (p == 2004) {
                        bracketed_paste = 1;
                    }
                }
            }
            break;
        }
        case 'l': {
            int count = t->csi_has_param ? t->csi_nparams + 1 : 0;
            for (int i = 0; i < count; i++) {
                int p = t->csi_params[i];
                if (t->csi_private) {
                    if (p == 1049) {
                        for (int j = 0; j < t->cols * t->rows; j++) {
                            t->alt_grid[j] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                        }
                        if (t->is_alt_screen) {
                            t->is_alt_screen = 0;
                            t->grid = t->primary_grid;
                            t->kbd_flags = t->kbd_flags_main;
                        }
                        t->cursor_x = t->saved_cursor_x;
                        t->cursor_y = t->saved_cursor_y;
                        if (t->cursor_x >= t->cols) t->cursor_x = t->cols - 1;
                        if (t->cursor_y >= t->rows) t->cursor_y = t->rows - 1;
                        if (t->cursor_x < 0) t->cursor_x = 0;
                        if (t->cursor_y < 0) t->cursor_y = 0;
                        if (is_live) {
                            scroll_offset = 0;
                            dirty_all = 1;
                        }
                    } else if (p == 1048) {
                        t->cursor_x = t->saved_cursor_x;
                        t->cursor_y = t->saved_cursor_y;
                        if (t->cursor_x >= t->cols) t->cursor_x = t->cols - 1;
                        if (t->cursor_y >= t->rows) t->cursor_y = t->rows - 1;
                        if (t->cursor_x < 0) t->cursor_x = 0;
                        if (t->cursor_y < 0) t->cursor_y = 0;
                        if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                    } else if (p == 1047) {
                        for (int j = 0; j < t->cols * t->rows; j++) {
                            t->alt_grid[j] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                        }
                        if (t->is_alt_screen) {
                            t->is_alt_screen = 0;
                            t->grid = t->primary_grid;
                            t->kbd_flags = t->kbd_flags_main;
                            if (is_live) {
                                scroll_offset = 0;
                                dirty_all = 1;
                            }
                        }
                    } else if (p == 47) {
                        if (t->is_alt_screen) {
                            t->is_alt_screen = 0;
                            t->grid = t->primary_grid;
                            t->kbd_flags = t->kbd_flags_main;
                            if (is_live) {
                                scroll_offset = 0;
                                dirty_all = 1;
                            }
                        }
                    } else if (p == 2026) {
                        in_sync_update = 0;
                    } else if (p == 1) {
                        app_cursor_keys = 0;
                    } else if (p == 8) {
                        decarm_mode = 0;
                    } else if (p == 25) {
                        t->cursor_visible = 0;
                        if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                    } else if (p == MOUSE_MODE_NORMAL || p == MOUSE_MODE_BUTTON_EVENT || p == MOUSE_MODE_ANY_EVENT) {
                        mouse_mode = MOUSE_MODE_OFF;
                    } else if (p == 1006) {
                        mouse_sgr = 0;
                    } else if (p == 1004) {
                        focus_tracking = 0;
                    } else if (p == 2004) {
                        bracketed_paste = 0;
                    }
                }
            }
            break;
        }
        case 's':
            t->saved_cursor_x = t->cursor_x;
            t->saved_cursor_y = t->cursor_y;
            t->saved_wrap_pending = t->wrap_pending;
            break;
        case 'u':
            // Kitty keyboard protocol: CSI > flags u (push), CSI < n u (pop),
            // CSI ? u (query), CSI = flags ; mode u (set). Bare CSI u restores
            // the cursor as before.
            if (t->csi_private == '?') {
                if (!t->csi_has_param && is_live && pty_master >= 0) {
                    char resp[24];
                    int rlen = snprintf(resp, sizeof(resp), "\x1b[?%uu", kbd_current_flags(t));
                    if (rlen > 0) pty_write(pty_master, resp, (size_t)rlen);
                }
            } else if (t->csi_private == '>') {
                uint32_t val = t->csi_has_param ? (uint32_t)t->csi_params[0] : 0;
                kbd_push_flags(t, val);
            } else if (t->csi_private == '<') {
                int n = t->csi_has_param ? t->csi_params[0] : 1;
                if (n < 1) n = 1;
                kbd_pop_flags(t, n);
            } else if (t->csi_private == '=') {
                uint32_t val = t->csi_has_param ? (uint32_t)t->csi_params[0] : 0;
                int mode = (t->csi_nparams >= 1) ? t->csi_params[1] : 1;
                if (mode < 1 || mode > 3) mode = 1;
                kbd_set_flags(t, val, mode);
            } else if (!t->csi_has_param && !t->csi_private) {
                t->cursor_x = t->saved_cursor_x;
                t->cursor_y = t->saved_cursor_y;
                t->wrap_pending = t->saved_wrap_pending;
                if (t->cursor_x >= t->cols) { t->cursor_x = t->cols - 1; t->wrap_pending = 0; }
                if (t->cursor_y >= t->rows) t->cursor_y = t->rows - 1;
                if (t->cursor_x < 0) t->cursor_x = 0;
                if (t->cursor_y < 0) t->cursor_y = 0;
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            }
            break;
        case 'n': {
            if (is_live && pty_master >= 0 && !t->csi_private) {
                if (p1 == 6) {
                    char resp[32];
                    int len = snprintf(resp, sizeof(resp), "\x1b[%d;%dR", t->cursor_y + 1, t->cursor_x + 1);
                    if (len > 0) pty_write(pty_master, resp, (size_t)len);
                } else if (p1 == 5) {
                    pty_write(pty_master, "\x1b[0n", 4);
                }
            }
            break;
        }
        case 'c': {
            if (is_live && pty_master >= 0 && !t->csi_private && (p1 == 0 || !t->csi_has_param)) {
                pty_write(pty_master, "\x1b[?6c", 5);
            }
            break;
        }
        case 'm':
            if (!t->csi_private) handle_sgr_internal(t);
            break;
        case 'p': {
            // DECRQM answer to CSI ? Pd $ p (see decrqm_mode_state). The
            // response shape is what xui's capability parser recognizes:
            // a CSI ending in 'p' carrying "?Pd" and ";Ps$".
            if (t->csi_private == '?' && t->csi_has_dollar && is_live && pty_master >= 0) {
                char resp[32];
                int rlen = snprintf(resp, sizeof(resp), "\x1b[?%d;%d$p", p1, decrqm_mode_state(t, p1));
                if (rlen > 0) pty_write(pty_master, resp, (size_t)rlen);
            }
            break;
        }
        case 'q':
            // DECSCUSR is CSI Ps SP q — non-private only. Gate on that so
            // probes like XTVERSION (CSI > 0 q) cannot clobber the style.
            if (!t->csi_private && p1 >= 0 && p1 <= 6) {
                cursor_style = p1;
                if (p1 == 0) cursor_blink_enabled = default_cursor_blink;
                else if (p1 == 1 || p1 == 3 || p1 == 5) cursor_blink_enabled = 1;
                else if (p1 == 2 || p1 == 4 || p1 == 6) cursor_blink_enabled = 0;
                if (is_live) dirty_all = 1;
            }
            break;
        case 'S': {
            int n = (p1 > 0) ? p1 : 1;
            term_scroll_up_internal(t, n, is_live);
            break;
        }
        case 'T': {
            int n = (p1 > 0) ? p1 : 1;
            term_scroll_down_internal(t, n, is_live);
            break;
        }
        case 'r': {
            if (!t->csi_private) {
                int top = (p1 > 0) ? p1 - 1 : 0;
                int bot = (p2 > 0) ? p2 - 1 : t->rows - 1;
                if (top >= 0 && top < bot && bot < t->rows) {
                    t->top_margin = top;
                    t->bottom_margin = bot;
                } else {
                    t->top_margin = 0;
                    t->bottom_margin = t->rows - 1;
                }
                t->cursor_x = 0;
                t->cursor_y = 0;
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            }
            break;
        }
        case 't':
            break;
    }
}

// --- Locale-independent character widths ---
// wcwidth() depends on the C library locale: a terminal launched from a
// minimal session (no LANG/LC_ALL) gets the C locale, and double-width Hanzi
// collapse into one cell with overlapping glyphs. These tables cover the
// ranges that matter in practice; everything else falls through to wcwidth().

typedef struct { uint32_t lo, hi, width; } CharWidthRange;

static const CharWidthRange wide_width_ranges[] = {
    {0x1100, 0x115F, 2},    // Hangul Jamo initial consonants
    {0x2329, 0x232A, 2},    // angle brackets
    {0x2E80, 0x303E, 2},    // CJK radicals, Kangxi, CJK symbols & punctuation
    {0x3041, 0x4DBF, 2},    // Hiragana, Katakana, Bopomofo, CJK Extension A
    {0x4E00, 0x9FFF, 2},    // CJK Unified Ideographs
    {0xA960, 0xA97C, 2},    // Hangul Jamo Extended-A
    {0xAC00, 0xD7A3, 2},    // Hangul syllables
    {0xF900, 0xFAFF, 2},    // CJK Compatibility Ideographs
    {0xFE10, 0xFE19, 2},    // Vertical forms
    {0xFE30, 0xFE52, 2},    // CJK Compatibility Forms
    {0xFE54, 0xFE66, 2},
    {0xFE68, 0xFE6B, 2},
    {0xFF00, 0xFF60, 2},    // Fullwidth forms
    {0xFFE0, 0xFFE6, 2},    // Fullwidth signs
    {0x1F200, 0x1F24F, 2},  // Enclosed Ideographic Supplement
    {0x1F300, 0x1F64F, 2},  // Emoji
    {0x1F680, 0x1F6FF, 2},
    {0x1F900, 0x1F9FF, 2},
    {0x1FA70, 0x1FAFF, 2},
    {0x20000, 0x2FFFF, 2},  // CJK Extension B and beyond
    {0x30000, 0x3134F, 2},  // CJK Extension G and beyond
};

static const CharWidthRange zero_width_ranges[] = {
    {0x0300, 0x036F, 0},    // Combining Diacritical Marks
    {0x0483, 0x0489, 0},
    {0x0591, 0x05BD, 0},    // Hebrew points
    {0x0610, 0x061A, 0},    // Arabic marks
    {0x064B, 0x065F, 0},
    {0x0670, 0x0670, 0},
    {0x06D6, 0x06DC, 0},
    {0x0E31, 0x0E31, 0},    // Thai marks
    {0x0E34, 0x0E3A, 0},
    {0x0E47, 0x0E4E, 0},
    {0x1AB0, 0x1AFF, 0},    // Combining Diacritical Marks Extended
    {0x1DC0, 0x1DFF, 0},    // Combining Diacritical Marks Supplement
    {0x200B, 0x200F, 0},    // ZWSP, ZWNJ, ZWJ, LRM, RLM
    {0x202A, 0x202E, 0},    // Directional formats
    {0x2060, 0x2064, 0},    // Invisible operators
    {0x206A, 0x206F, 0},
    {0xFE00, 0xFE0F, 0},    // Variation Selectors
    {0xFE20, 0xFE2F, 0},    // Combining Half Marks
    {0x1F3FB, 0x1F3FF, 0},  // Emoji modifiers (skin tones)
    {0xE0100, 0xE01EF, 0},  // Variation Selectors Supplement
};

static int term_char_width(uint32_t cp) {
    for (size_t i = 0; i < sizeof(wide_width_ranges) / sizeof(wide_width_ranges[0]); i++) {
        if (cp >= wide_width_ranges[i].lo && cp <= wide_width_ranges[i].hi) return 2;
    }
    for (size_t i = 0; i < sizeof(zero_width_ranges) / sizeof(zero_width_ranges[0]); i++) {
        if (cp >= zero_width_ranges[i].lo && cp <= zero_width_ranges[i].hi) return 0;
    }
    int w = wcwidth((wchar_t)cp);
    if (w >= 0) return w;
    if (cp >= 0x1F300 && cp <= 0x1FAFF) return 2;  // emoji fallback
    return 1;
}

static void term_put_codepoint_internal(Terminal *t, uint32_t cp, int is_live) {
    switch (cp) {
        case '\r':
            t->cursor_x = 0;
            t->wrap_pending = 0;
            break;
        case '\n':
            term_linefeed_internal(t, is_live);
            break;
        case '\b':
            t->wrap_pending = 0;
            if (t->cursor_x > 0) t->cursor_x--;
            if (is_live) mark_line_dirty(t->cursor_y, t->rows);
            break;
        case '\t':
            t->wrap_pending = 0;
            t->cursor_x = (t->cursor_x + 8) & ~7;
            if (t->cursor_x >= t->cols) {
                t->cursor_x = 0;
                term_linefeed_internal(t, is_live);
            }
            break;
        default:
            if (cp >= 32) {
                int w = term_char_width(cp);
                if (w == 0) return;

                // Deferred auto-wrap: if the previous printable char filled the
                // line, wrap to col 0 of the next line first (exactly one LF).
                if (t->wrap_pending) {
                    t->wrap_pending = 0;
                    t->cursor_x = 0;
                    term_linefeed_internal(t, is_live);
                }

                if (w == 2) {
                    if (t->cursor_x + 1 >= t->cols) {
                        t->cursor_x = 0;
                        term_linefeed_internal(t, is_live);
                    }
                    if (t->cursor_x > 0 && (t->grid[t->cursor_y * t->cols + t->cursor_x].flags & FLAG_WIDE_DUMMY)) {
                        t->grid[t->cursor_y * t->cols + t->cursor_x - 1] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    }
                    t->grid[t->cursor_y * t->cols + t->cursor_x] = (Cell){cp, t->cur_fg, t->cur_bg, t->cur_flags | FLAG_WIDE};
                    if (t->cursor_x + 1 < t->cols) {
                        t->grid[t->cursor_y * t->cols + t->cursor_x + 1] = (Cell){' ', t->cur_fg, t->cur_bg, t->cur_flags | FLAG_WIDE_DUMMY};
                    }
                    if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                    t->cursor_x += 2;
                    if (t->cursor_x >= t->cols) {
                        t->wrap_pending = 1;
                        t->cursor_x = t->cols - 1;
                    }
                } else {
                    if (t->cursor_x >= t->cols) {
                        t->cursor_x = 0;
                        term_linefeed_internal(t, is_live);
                    }
                    if (t->cursor_x > 0 && (t->grid[t->cursor_y * t->cols + t->cursor_x].flags & FLAG_WIDE_DUMMY)) {
                        t->grid[t->cursor_y * t->cols + t->cursor_x - 1] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                    }
                    if (t->grid[t->cursor_y * t->cols + t->cursor_x].flags & FLAG_WIDE) {
                        if (t->cursor_x + 1 < t->cols) {
                            t->grid[t->cursor_y * t->cols + t->cursor_x + 1] = (Cell){' ', t->cur_fg, t->cur_bg, 0};
                        }
                    }
                    t->grid[t->cursor_y * t->cols + t->cursor_x] = (Cell){cp, t->cur_fg, t->cur_bg, t->cur_flags};
                    if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                    t->cursor_x++;
                    if (t->cursor_x >= t->cols) {
                        t->wrap_pending = 1;
                        t->cursor_x = t->cols - 1;
                    }
                }
            }
            break;
    }
}

// Base64 Decode helper
static int b64_decode(const char *in, size_t in_len, char *out, size_t out_max) {
    static const signed char b_table[256] = {
        ['A']=0,['B']=1,['C']=2,['D']=3,['E']=4,['F']=5,['G']=6,['H']=7,
        ['I']=8,['J']=9,['K']=10,['L']=11,['M']=12,['N']=13,['O']=14,['P']=15,
        ['Q']=16,['R']=17,['S']=18,['T']=19,['U']=20,['V']=21,['W']=22,['X']=23,
        ['Y']=24,['Z']=25,['a']=26,['b']=27,['c']=28,['d']=29,['e']=30,['f']=31,
        ['g']=32,['h']=33,['i']=34,['j']=35,['k']=36,['l']=37,['m']=38,['n']=39,
        ['o']=40,['p']=41,['q']=42,['r']=43,['s']=44,['t']=45,['u']=46,['v']=47,
        ['w']=48,['x']=49,['y']=50,['z']=51,['0']=52,['1']=53,['2']=54,['3']=55,
        ['4']=56,['5']=57,['6']=58,['7']=59,['8']=60,['9']=61,['+']=62,['/']=63
    };
    size_t out_len = 0;
    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < in_len; i++) {
        unsigned char c = in[i];
        if (c == '=') break;
        if (c > 127 || (b_table[c] == 0 && c != 'A')) continue;
        buf = (buf << 6) | b_table[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out_len + 1 < out_max) {
                out[out_len++] = (buf >> bits) & 0xFF;
            }
        }
    }
    out[out_len] = '\0';
    return out_len;
}

// OSC 133 shell integration prompt marks (port of kitty's shell_prompt_marking).
// buf points just past "133;". 'A' marks a prompt start (with optional tokens:
// k=s secondary prompt, click_events=1/2, special_key=1); 'C' marks command
// output. 'B' and 'D' carry no line state, matching kitty.
static void shell_prompt_marking(Terminal *t, const char *buf) {
    if (t->is_alt_screen) return;
    int y = t->cursor_y;
    if (y < 0 || y >= t->rows || !t->prompt_kind) return;
    char ch = buf[0];
    if (ch == 'A') {
        uint8_t pk = PK_PROMPT_START;
        // Prompt settings reset at every prompt (kitty does the same)
        prompt_supports_click_events = 0;
        prompt_relative_click = 0;
        prompt_special_keys = 0;
        const char *p = buf + 1;
        while (*p) {
            const char *semi = strchr(p, ';');
            size_t len = semi ? (size_t)(semi - p) : strlen(p);
            if (len == 3 && strncmp(p, "k=s", 3) == 0) pk = PK_SECONDARY_PROMPT;
            else if (len == 14 && strncmp(p, "click_events=1", 14) == 0) {
                prompt_supports_click_events = 1;
            } else if (len == 14 && strncmp(p, "click_events=2", 14) == 0) {
                prompt_supports_click_events = 1;
                prompt_relative_click = 1;
            } else if (len == 13 && strncmp(p, "special_key=1", 13) == 0) {
                prompt_special_keys = 1;
            }
            // redraws=0 and friends: ignored
            if (!semi) break;
            p = semi + 1;
        }
        t->prompt_kind[y] = pk;
    } else if (ch == 'C') {
        t->prompt_kind[y] = PK_OUTPUT_START;
    }
}

#define OSC_BUF_MAX (4 * 1024 * 1024)

static int b64_encode(const char *in, size_t in_len, char *out, size_t out_max) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 3) {
        uint32_t v = ((uint32_t)(unsigned char)in[i]) << 16;
        if (i + 1 < in_len) v |= ((uint32_t)(unsigned char)in[i + 1]) << 8;
        if (i + 2 < in_len) v |= (uint32_t)(unsigned char)in[i + 2];
        if (o + 4 >= out_max) break;
        out[o++] = table[(v >> 18) & 0x3F];
        out[o++] = table[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < in_len) ? table[(v >> 6) & 0x3F] : '=';
        out[o++] = (i + 2 < in_len) ? table[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return (int)o;
}

// OSC 52 clipboard access: OSC 52 ; where ; base64-data ST
// where: 'p' = PRIMARY, 'c'/'s' = CLIPBOARD, absent = both (legacy form).
// where == "?" is a query: the terminal replies with
// OSC 52 ; where ; base64-data ST carrying the current selection contents.
static void handle_osc52(const char *buf, int is_live) {
    const char *p = buf + 3;  // skip "52;"
    const char *semi = strchr(p, ';');
    const char *where = NULL;
    const char *data;
    if (semi) { where = p; data = semi + 1; }
    else { data = p; }

    int to_clipboard = 1, to_primary = 0;
    if (where) {
        if (*where == 'p') { to_clipboard = 0; to_primary = 1; }
        // 'c', 's' and anything else: clipboard
    } else {
        to_primary = 1;  // legacy form without a where field: set both
    }

    // Query
    if (data[0] == '?' && data[1] == '\0') {
        if (!is_live || !dpy || !win || pty_master < 0) return;
        clipboard_fetch_mode = CLIPBOARD_FETCH_QUERY;
        osc52_query_where = to_primary ? 'p' : 'c';
        XConvertSelection(dpy, to_primary ? XA_PRIMARY : atom_clipboard,
                          atom_utf8, atom_sel_data, win, CurrentTime);
        return;
    }

    // Write: decode base64 and own the selections
    size_t data_len = strlen(data);
    if (data_len == 0) return;
    size_t dlen = data_len * 3 / 4 + 2;
    char *text = malloc(dlen);
    if (!text) return;
    int tn = b64_decode(data, data_len, text, dlen);
    free(text);
    if (tn <= 0) return;
    free(sel_text);
    sel_text = malloc((size_t)tn + 1);
    if (!sel_text) return;
    tn = b64_decode(data, data_len, sel_text, (size_t)tn + 1);
    if (tn <= 0) { free(sel_text); sel_text = NULL; return; }
    if (!dpy || !win) return;
    if (to_clipboard) XSetSelectionOwner(dpy, atom_clipboard, win, CurrentTime);
    if (to_primary) XSetSelectionOwner(dpy, XA_PRIMARY, win, CurrentTime);
}

static void term_put_byte_internal(Terminal *t, unsigned char c, int is_live) {
    switch (t->state) {
        case STATE_NORMAL:
            if (c == 0x1B) {
                t->state = STATE_ESC;
                return;
            }
            if (c < 0x80) {
                t->utf8_remain = 0;
                term_put_codepoint_internal(t, c, is_live);
            } else if ((c & 0xE0) == 0xC0) {
                t->utf8_cp = c & 0x1F;
                t->utf8_remain = 1;
            } else if ((c & 0xF0) == 0xE0) {
                t->utf8_cp = c & 0x0F;
                t->utf8_remain = 2;
            } else if ((c & 0xF8) == 0xF0) {
                t->utf8_cp = c & 0x07;
                t->utf8_remain = 3;
            } else if ((c & 0xC0) == 0x80 && t->utf8_remain > 0) {
                t->utf8_cp = (t->utf8_cp << 6) | (c & 0x3F);
                t->utf8_remain--;
                if (t->utf8_remain == 0) {
                    term_put_codepoint_internal(t, t->utf8_cp, is_live);
                }
            } else {
                t->utf8_remain = 0;
            }
            break;

        case STATE_ESC:
            if (c == '[') {
                t->state = STATE_CSI;
                t->csi_nparams = 0;
                t->csi_has_param = 0;
                t->csi_private = 0;
                t->csi_has_dollar = 0;
                memset(t->csi_params, 0, sizeof(t->csi_params));
            } else if (c == ']') {
                t->state = STATE_OSC;
                t->osc_len = 0;
            } else if (c == '_' || c == 'P') {
                t->state = STATE_APC;
            } else if (c == '(' || c == ')' || c == '*' || c == '+' || c == '#' || c == '%') {
                t->state = STATE_CHARSET;
            } else if (c == 'M') {
                int top = (t->top_margin >= 0 && t->top_margin < t->rows) ? t->top_margin : 0;
                if (t->cursor_y == top) {
                    term_scroll_down_internal(t, 1, is_live);
                } else if (t->cursor_y > 0) {
                    t->cursor_y--;
                    if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                }
                t->state = STATE_NORMAL;
            } else if (c == 'E') {
                t->cursor_x = 0;
                t->wrap_pending = 0;
                term_linefeed_internal(t, is_live);
                t->state = STATE_NORMAL;
            } else if (c == 'D') {
                term_linefeed_internal(t, is_live);
                t->state = STATE_NORMAL;
            } else if (c == '7') {
                t->saved_cursor_x = t->cursor_x;
                t->saved_cursor_y = t->cursor_y;
                t->saved_wrap_pending = t->wrap_pending;
                t->state = STATE_NORMAL;
            } else if (c == '8') {
                t->cursor_x = t->saved_cursor_x;
                t->cursor_y = t->saved_cursor_y;
                t->wrap_pending = t->saved_wrap_pending;
                if (t->cursor_x >= t->cols) { t->cursor_x = t->cols - 1; t->wrap_pending = 0; }
                if (t->cursor_y >= t->rows) t->cursor_y = t->rows - 1;
                if (t->cursor_x < 0) t->cursor_x = 0;
                if (t->cursor_y < 0) t->cursor_y = 0;
                if (is_live) mark_line_dirty(t->cursor_y, t->rows);
                t->state = STATE_NORMAL;
            } else {
                t->state = STATE_NORMAL;
            }
            break;

        case STATE_CSI:
            if (c == 0x18 || c == 0x1A) {  // CAN/SUB cancel the sequence
                t->state = STATE_NORMAL;
                break;
            }
            if (c == 0x1B) {  // ESC resyncs
                t->state = STATE_ESC;
                break;
            }
            if (c == '?' || c == '>' || c == '<' || c == '=') {
                t->csi_private = c;
            } else if (c == '$') {
                t->csi_has_dollar = 1;   // DECRQM intermediate
            } else if (c >= '0' && c <= '9') {
                // Clamp the accumulation: huge params ("ESC[99999999999H")
                // would otherwise overflow int (UB). Values above ~1M are
                // all "very large" for our purposes (coords, counts).
                int v = t->csi_params[t->csi_nparams];
                if (v < 1000000) t->csi_params[t->csi_nparams] = v * 10 + (c - '0');
                t->csi_has_param = 1;
            } else if (c == ';') {
                if (t->csi_nparams < MAX_CSI_PARAMS - 1) t->csi_nparams++;
                t->csi_has_param = 1;
            } else if (c >= 0x40 && c <= 0x7E) {
                handle_csi_internal(t, c, is_live);
                t->state = STATE_NORMAL;
            }
            break;

        case STATE_OSC:
            if (c == 0x18 || c == 0x1A) {  // CAN/SUB cancel
                t->osc_len = 0;
                t->state = STATE_NORMAL;
                break;
            }
            if (c == 0x07 || c == 0x1B || c == 0x9C) {
                if (t->osc_buf) t->osc_buf[t->osc_len] = '\0';
                const char *osc = t->osc_buf ? t->osc_buf : "";
                if (is_live) {
                    if ((osc[0] == '0' || osc[0] == '2') && osc[1] == ';') {
                        if (dpy && win) {
                            set_window_title(&osc[2]);
                            XFlush(dpy);
                        }
                    } else if (strncmp(osc, "52;", 3) == 0) {
                        handle_osc52(osc, is_live);
                    } else if (strncmp(osc, "133;", 4) == 0) {
                        shell_prompt_marking(t, osc + 4);
                    }
                }
                t->state = (c == 0x1B) ? STATE_ESC : STATE_NORMAL;
            } else {
                if (!t->osc_buf || t->osc_len + 1 >= t->osc_cap) {
                    if (t->osc_cap < OSC_BUF_MAX) {
                        size_t newcap = t->osc_cap ? t->osc_cap * 2 : 1024;
                        if (newcap > OSC_BUF_MAX) newcap = OSC_BUF_MAX;
                        char *nb = realloc(t->osc_buf, newcap);
                        if (!nb) { t->osc_len = 0; break; }
                        t->osc_buf = nb;
                        t->osc_cap = newcap;
                    } else {
                        // at capacity: drop the partial sequence and resync
                        t->osc_len = 0;
                        break;
                    }
                }
                t->osc_buf[t->osc_len++] = c;
            }
            break;

        case STATE_APC:
            if (c == 0x18 || c == 0x1A) {
                t->state = STATE_NORMAL;
            } else if (c == 0x07 || c == 0x9C) {
                t->state = STATE_NORMAL;
            } else if (c == 0x1B) {
                t->state = STATE_ESC;
            }
            break;

        case STATE_CHARSET:
            if (c == 0x18 || c == 0x1A) {
                t->state = STATE_NORMAL;
                break;
            }
            if (c == 0x1B) {
                t->state = STATE_ESC;
                break;
            }
            t->state = STATE_NORMAL;
            break;
    }
}

static Cell get_cell(int r, int c) {
    if (replay_mode) {
        if (r < replay_term.rows && c < replay_term.cols) {
            return replay_term.grid[r * replay_term.cols + c];
        }
        return (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }

    if (live_term.is_alt_screen || scroll_offset == 0) {
        if (r < 0 || r >= rows || c < 0 || c >= cols)
            return (Cell){' ', COLOR_FG, COLOR_BG, 0};
        return live_term.grid[r * cols + c];
    }
    int from_bottom = (rows - 1 - r) + scroll_offset;
    if (from_bottom < rows) {
        int active_r = rows - 1 - from_bottom;
        if (active_r < 0 || active_r >= rows || c < 0 || c >= cols)
            return (Cell){' ', COLOR_FG, COLOR_BG, 0};
        return live_term.grid[active_r * cols + c];
    }
    int hist_steps = from_bottom - rows;
    if (hist_steps >= hist_count) {
        return (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }
    int hist_idx = (hist_head - 1 - hist_steps + hist_max * 4) % hist_max;
    if (!history[hist_idx] || c >= hist_cols[hist_idx]) {
        return (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }
    return history[hist_idx][c];
}

static void term_reset(Terminal *t) {
    for (int i = 0; i < t->cols * t->rows; i++) {
        t->primary_grid[i] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
        t->alt_grid[i] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }
    t->is_alt_screen = 0;
    t->grid = t->primary_grid;
    t->cursor_x = 0;
    t->cursor_y = 0;
    t->saved_cursor_x = 0;
    t->saved_cursor_y = 0;
    t->wrap_pending = 0;
    t->saved_wrap_pending = 0;
    t->top_margin = 0;
    t->bottom_margin = t->rows - 1;
    t->cursor_visible = 1;
    t->cur_fg = COLOR_FG;
    t->cur_bg = COLOR_BG;
    t->cur_flags = 0;
    t->state = STATE_NORMAL;
    t->csi_nparams = 0;
    t->csi_has_param = 0;
    t->csi_private = 0;
    memset(t->csi_params, 0, sizeof(t->csi_params));
    t->osc_len = 0;
    if (t->prompt_kind) memset(t->prompt_kind, 0, (size_t)t->rows);
    t->utf8_cp = 0;
    t->utf8_remain = 0;
    memset(t->kbd_flags_main, 0, sizeof(t->kbd_flags_main));
    memset(t->kbd_flags_alt, 0, sizeof(t->kbd_flags_alt));
    t->kbd_flags = t->kbd_flags_main;
}

static void scrub_to_chunk(int target_chunk) {
    if (target_chunk < 0) target_chunk = 0;
    if (target_chunk >= flight_count) target_chunk = flight_count - 1;
    replay_chunk_idx = target_chunk;

    // Reset replay terminal to clean baseline
    term_reset(&replay_term);

    // Replay all chunks deterministically from beginning to target_chunk
    for (int i = 0; i <= target_chunk; i++) {
        int idx = (flight_total_recorded >= MAX_FLIGHT_CHUNKS) ?
                  (flight_head - flight_count + i + MAX_FLIGHT_CHUNKS * 2) % MAX_FLIGHT_CHUNKS : i;
        FlightChunk *fc = &flight_log[idx];
        if (fc->data) {
            for (size_t b = 0; b < fc->len; b++) {
                term_put_byte_internal(&replay_term, (unsigned char)fc->data[b], 0);
            }
        }
    }

    dirty_all = 1;
}

static void export_asciinema(void) {
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    char fname[128];
    snprintf(fname, sizeof(fname), "session_%04d%02d%02d_%02d%02d%02d.cast",
             tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);

    FILE *f = fopen(fname, "w");
    if (!f) return;

    fprintf(f, "{\"version\": 2, \"width\": %d, \"height\": %d, \"timestamp\": %ld, \"title\": \"DWM Terminal Flight Session\"}\n",
            cols, rows, (long)t);

    if (flight_count > 0) {
        int start_idx = (flight_total_recorded >= MAX_FLIGHT_CHUNKS) ? flight_head : 0;
        uint64_t base_ts = flight_log[start_idx].ts_us;

        for (int i = 0; i < flight_count; i++) {
            int idx = (start_idx + i) % MAX_FLIGHT_CHUNKS;
            FlightChunk *fc = &flight_log[idx];
            double sec = (double)(fc->ts_us - base_ts) / 1000000.0;

            fprintf(f, "[%.6f, \"o\", \"", sec);
            if (fc->data) {
                for (size_t j = 0; j < fc->len; j++) {
                    unsigned char c = (unsigned char)fc->data[j];
                    if (c == '"') fputs("\\\"", f);
                    else if (c == '\\') fputs("\\\\", f);
                    else if (c == '\b') fputs("\\b", f);
                    else if (c == '\f') fputs("\\f", f);
                    else if (c == '\n') fputs("\\n", f);
                    else if (c == '\r') fputs("\\r", f);
                    else if (c == '\t') fputs("\\t", f);
                    else if (c < 32) fprintf(f, "\\u%04x", c);
                    else fputc(c, f);
                }
            }
            fprintf(f, "\"]\n");
        }
    }

    fclose(f);
    snprintf(hud_message, sizeof(hud_message), "Exported: %s", fname);
    dirty_all = 1;
}

static int is_selected(int r, int c) {
    if (replay_mode) return 0;
    if (!sel_active && sel_start_r < 0) return 0;
    if (sel_start_r < 0 || sel_end_r < 0) return 0;

    int sr = sel_start_r, sc = sel_start_c;
    int er = sel_end_r, ec = sel_end_c;

    if (sr > er || (sr == er && sc > ec)) {
        int tr = sr; sr = er; er = tr;
        int tc = sc; sc = ec; ec = tc;
    }

    if (r < sr || r > er) return 0;
    if (sr == er) return (c >= sc && c <= ec);
    if (r == sr) return (c >= sc);
    if (r == er) return (c <= ec);
    return 1;
}

static int codepoint_to_utf8(uint32_t cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp; return 1;
    } else if (cp < 0x800) {
        out[0] = 0xC0 | (cp >> 6); out[1] = 0x80 | (cp & 0x3F); return 2;
    } else if (cp < 0x10000) {
        out[0] = 0xE0 | (cp >> 12); out[1] = 0x80 | ((cp >> 6) & 0x3F); out[2] = 0x80 | (cp & 0x3F); return 3;
    } else {
        out[0] = 0xF0 | (cp >> 18); out[1] = 0x80 | ((cp >> 12) & 0x3F); out[2] = 0x80 | ((cp >> 6) & 0x3F); out[3] = 0x80 | (cp & 0x3F); return 4;
    }
}

static int sel_text_grow(char **buf, size_t *cap, size_t needed) {
    if (needed < *cap) return 1;
    size_t new_cap = *cap;
    while (new_cap <= needed) {
        if (new_cap > SIZE_MAX / 2) return 0;
        new_cap *= 2;
    }
    char *new_buf = realloc(*buf, new_cap);
    if (!new_buf) return 0;
    *buf = new_buf;
    *cap = new_cap;
    return 1;
}

// Forward declarations for the Wayland backend (defined in the USE_WAYLAND
// section below; only referenced from guarded call sites).
static void wayland_copy_selection(void);
#ifdef USE_WAYLAND
static void wayland_copy_primary(void);
static void wayland_paste_clipboard(void);
#endif

static void copy_selection_text(void) {
    if (sel_start_r < 0 || sel_end_r < 0) return;

    int sr = sel_start_r, sc = sel_start_c;
    int er = sel_end_r, ec = sel_end_c;
    if (sr > er || (sr == er && sc > ec)) {
        int tr = sr; sr = er; er = tr;
        int tc = sc; sc = ec; ec = tc;
    }

    size_t cap = 4096, len = 0;
    free(sel_text);
    sel_text = malloc(cap);
    if (!sel_text) return;

    for (int r = sr; r <= er; r++) {
        int c_start = (r == sr) ? sc : 0;
        int c_end = (r == er) ? ec : cols - 1;

        int line_end = c_end;
        while (line_end >= c_start) {
            Cell cell = get_cell(r, line_end);
            if (cell.codepoint != ' ' && cell.codepoint != 0) break;
            line_end--;
        }

        for (int c = c_start; c <= line_end; c++) {
            Cell cell = get_cell(r, c);
            char u[8];
            int n = codepoint_to_utf8(cell.codepoint ? cell.codepoint : ' ', u);
            if (!sel_text_grow(&sel_text, &cap, len + (size_t)n + 2)) {
                free(sel_text);
                sel_text = NULL;
                return;
            }
            memcpy(&sel_text[len], u, (size_t)n);
            len += (size_t)n;
        }

        if (r < er) {
            if (!sel_text_grow(&sel_text, &cap, len + 2)) {
                free(sel_text);
                sel_text = NULL;
                return;
            }
            sel_text[len++] = '\n';
        }
    }
    sel_text[len] = '\0';

    if (dpy && win) {
        XSetSelectionOwner(dpy, XA_PRIMARY, win, CurrentTime);
        XSetSelectionOwner(dpy, atom_clipboard, win, CurrentTime);
    }
#ifdef USE_WAYLAND
    // On Wayland there are no X selections: push the text into the
    // wl_data_device clipboard and the primary selection instead.
    if (use_wayland) {
        wayland_copy_selection();
        wayland_copy_primary();
    }
#endif
}

static void select_word_at(int r, int c) {
    if (r < 0 || r >= rows || c < 0 || c >= cols) return;
    Cell cur = get_cell(r, c);
    int target_is_space = (cur.codepoint == ' ' || cur.codepoint == 0);
    int sc = c, ec = c;
    while (sc > 0) {
        Cell prev = get_cell(r, sc - 1);
        int is_space = (prev.codepoint == ' ' || prev.codepoint == 0);
        if (is_space != target_is_space) break;
        sc--;
    }
    while (ec < cols - 1) {
        Cell next = get_cell(r, ec + 1);
        int is_space = (next.codepoint == ' ' || next.codepoint == 0);
        if (is_space != target_is_space) break;
        ec++;
    }
    sel_start_r = sel_end_r = r;
    sel_start_c = sc;
    sel_end_c = ec;
    sel_active = 0;
    copy_selection_text();
    dirty_all = 1;
}

static void select_line_at(int r) {
    if (r < 0 || r >= rows) return;
    sel_start_r = sel_end_r = r;
    sel_start_c = 0;
    sel_end_c = cols - 1;
    sel_active = 0;
    copy_selection_text();
    dirty_all = 1;
}

static void reflow_terminal(void) {
    int new_cols = (win_w - padding_x * 2) / char_w;
    int new_rows = (win_h - padding_y * 2) / char_h;
    if (new_cols < 4) new_cols = 4;
    if (new_rows < 2) new_rows = 2;

    Cell *new_live_pri = calloc(new_rows * new_cols, sizeof(Cell));
    Cell *new_live_alt = calloc(new_rows * new_cols, sizeof(Cell));
    Cell *new_rep_pri = calloc(new_rows * new_cols, sizeof(Cell));
    Cell *new_rep_alt = calloc(new_rows * new_cols, sizeof(Cell));
    if (!new_live_pri || !new_live_alt || !new_rep_pri || !new_rep_alt) {
        free(new_live_pri);
        free(new_live_alt);
        free(new_rep_pri);
        free(new_rep_alt);
        return;
    }

    for (int r = 0; r < new_rows; r++) {
        for (int c = 0; c < new_cols; c++) {
            // All-or-nothing: if any source grid is missing (defensive; the
            // real init always allocates all four), blank the whole region
            // instead of reading a NULL grid.
            if (r < rows && c < cols &&
                live_term.primary_grid && live_term.alt_grid &&
                replay_term.primary_grid && replay_term.alt_grid) {
                new_live_pri[r * new_cols + c] = live_term.primary_grid[r * cols + c];
                new_live_alt[r * new_cols + c] = live_term.alt_grid[r * cols + c];
                new_rep_pri[r * new_cols + c] = replay_term.primary_grid[r * cols + c];
                new_rep_alt[r * new_cols + c] = replay_term.alt_grid[r * cols + c];
            } else {
                new_live_pri[r * new_cols + c] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                new_live_alt[r * new_cols + c] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                new_rep_pri[r * new_cols + c] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
                new_rep_alt[r * new_cols + c] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
            }
        }
    }
    free(live_term.primary_grid);
    free(live_term.alt_grid);
    free(live_term.prompt_kind);
    live_term.prompt_kind = NULL;
    free(replay_term.primary_grid);
    free(replay_term.alt_grid);
    free(replay_term.prompt_kind);
    replay_term.prompt_kind = NULL;

    live_term.primary_grid = new_live_pri;
    live_term.alt_grid = new_live_alt;
    live_term.grid = live_term.is_alt_screen ? live_term.alt_grid : live_term.primary_grid;

    replay_term.primary_grid = new_rep_pri;
    replay_term.alt_grid = new_rep_alt;
    replay_term.grid = replay_term.is_alt_screen ? replay_term.alt_grid : replay_term.primary_grid;

    cols = new_cols;
    rows = new_rows;
    live_term.cols = new_cols;
    live_term.rows = new_rows;
    live_term.top_margin = 0;
    live_term.bottom_margin = new_rows - 1;
    replay_term.cols = new_cols;
    replay_term.rows = new_rows;
    replay_term.top_margin = 0;
    replay_term.bottom_margin = new_rows - 1;

    // Reallocate prompt marks for the new row count
    live_term.prompt_kind = calloc(new_rows, 1);
    replay_term.prompt_kind = calloc(new_rows, 1);
    // prompt_kind may be NULL if calloc failed; shell_prompt_marking and the
    // render path must tolerate that (they guard on NULL).

    uint8_t *new_dirty = realloc(dirty, rows * sizeof(uint8_t));
    if (new_dirty) {
        dirty = new_dirty;
        dirty_cap = rows;
        memset(dirty, 1, rows * sizeof(uint8_t));
    }
    // If the realloc failed, dirty stays at its old (smaller) size; every
    // dirty[] access is guarded by dirty_cap, so rows past the old array
    // are simply treated as always-dirty.
    uint8_t *new_rr = realloc(rendered_rows, rows * sizeof(uint8_t));
    if (new_rr) { rendered_rows = new_rr; rendered_rows_cap = rows; }
    // Geometry changed: shm slot contents no longer correspond to pixels[] at
    // all — the next commit must copy and damage everything.
    memset(rendered_rows, 0, (size_t)(rendered_rows_cap > 0 ? rendered_rows_cap : 0));
    rendered_since_commit = 0;
    present_force_full = 1;

    dirty_all = 1;

    if (live_term.cursor_x >= cols) live_term.cursor_x = cols - 1;
    if (live_term.cursor_y >= rows) live_term.cursor_y = rows - 1;
    if (live_term.cursor_x < 0) live_term.cursor_x = 0;
    if (live_term.cursor_y < 0) live_term.cursor_y = 0;
    live_term.wrap_pending = 0;  // stale against the new geometry

    if (replay_term.cursor_x >= cols) replay_term.cursor_x = cols - 1;
    if (replay_term.cursor_y >= rows) replay_term.cursor_y = rows - 1;
    if (replay_term.cursor_x < 0) replay_term.cursor_x = 0;
    if (replay_term.cursor_y < 0) replay_term.cursor_y = 0;
    replay_term.wrap_pending = 0;

    // Prompt marks do not survive reflow reliably; clear them (click-to-move
    // resumes on the next prompt)
    if (live_term.prompt_kind) memset(live_term.prompt_kind, 0, (size_t)rows);
    if (replay_term.prompt_kind) memset(replay_term.prompt_kind, 0, (size_t)rows);

    struct winsize ws = {
        .ws_row = (unsigned short)rows,
        .ws_col = (unsigned short)cols,
        .ws_xpixel = (unsigned short)win_w,
        .ws_ypixel = (unsigned short)win_h
    };
    ioctl(pty_master, TIOCSWINSZ, &ws);
}

static void update_wm_normal_hints(void) {
    if (!dpy || !win) return;
    XSizeHints *hints = XAllocSizeHints();
    if (!hints) return;
    hints->flags = PResizeInc | PBaseSize | PMinSize;
    hints->width_inc = char_w;
    hints->height_inc = char_h;
    hints->base_width = padding_x * 2;
    hints->base_height = padding_y * 2;
    hints->min_width = padding_x * 2 + char_w * 4;
    hints->min_height = padding_y * 2 + char_h * 2;
    XSetWMNormalHints(dpy, win, hints);
    XFree(hints);
}

static void clear_shaped_cache(void);

static void set_font_size(int new_pt) {
    cursor_trail_reset();  // pixel geometry is about to change
    if (new_pt < 6) new_pt = 6;
    if (new_pt > 72) new_pt = 72;
    if (new_pt == font_pt) return;
    font_pt = new_pt;

    set_face_font_size(ft_face, font_pt);
    for (int i = 0; i < num_fallback_faces; i++) {
        if (FT_IS_SCALABLE(fallback_faces[i])) {
            set_face_font_size(fallback_faces[i], font_pt);
        } else if (fallback_faces[i]->num_fixed_sizes > 0) {
            FT_Select_Size(fallback_faces[i], 0);
        }
    }
    clear_glyph_cache();
    clear_shaped_cache();

    FT_Load_Char(ft_face, 'M', term_load_flags());
    compute_cell_metrics(ft_face, &char_w, &char_h);
    ascender_px = ft_face->size->metrics.ascender >> 6;

    reflow_terminal();
    update_wm_normal_hints();
}

static void resize_terminal(int new_w, int new_h) {
    cursor_trail_reset();  // pixel geometry is about to change
    if (new_w <= 0 || new_h <= 0) return;
    if (new_w == win_w && new_h == win_h) return;

    if (init_framebuffer(new_w, new_h) != 0) return;
    reflow_terminal();
}

// --- HarfBuzz shaped glyph cache (ligature glyphs, keyed by glyph index) ---
#define SHAPED_GLYPH_CACHE 2048
typedef struct {
    uint32_t gid;
    int width, height, left, top;
    uint8_t *bitmap;
} ShapedGlyph;
static ShapedGlyph shaped_cache[SHAPED_GLYPH_CACHE];

static void clear_shaped_cache(void) {
    for (int i = 0; i < SHAPED_GLYPH_CACHE; i++) {
        if (shaped_cache[i].bitmap) {
            free(shaped_cache[i].bitmap);
            shaped_cache[i].bitmap = NULL;
        }
        shaped_cache[i].gid = 0;
    }
}

static ShapedGlyph *get_shaped_glyph(uint32_t gid) {
    if (!ft_face || gid == 0) return NULL;
    uint32_t hash = (gid ^ (gid >> 16)) * 0x45D9F3B;
    uint32_t idx = hash % SHAPED_GLYPH_CACHE;
    for (int i = 0; i < 16; i++) {
        uint32_t slot = (idx + i) % SHAPED_GLYPH_CACHE;
        if (shaped_cache[slot].gid == gid) return &shaped_cache[slot];
        if (shaped_cache[slot].gid == 0) {
            if (FT_Load_Glyph(ft_face, (FT_UInt)gid, term_load_flags()) != 0) return NULL;
            FT_GlyphSlot g = ft_face->glyph;
            if (g->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) return NULL;
            shaped_cache[slot].gid = gid;
            shaped_cache[slot].width = g->bitmap.width;
            shaped_cache[slot].height = g->bitmap.rows;
            shaped_cache[slot].left = g->bitmap_left;
            shaped_cache[slot].top = g->bitmap_top;
            size_t sz = (size_t)g->bitmap.width * g->bitmap.rows;
            shaped_cache[slot].bitmap = NULL;
            if (sz > 0) {
                shaped_cache[slot].bitmap = malloc(sz);
                if (!shaped_cache[slot].bitmap) return NULL;
                memcpy(shaped_cache[slot].bitmap, g->bitmap.buffer, sz);
            }
            return &shaped_cache[slot];
        }
    }
    return NULL;
}

// Map shaped glyph clusters to cell ranges: glyph gi covers cells
// [out_start[gi], out_end[gi]) of a run of run_len cells. The out_* arrays
// must hold glen entries each. Returns the number of mapped glyphs.
static int term_ligature_ranges(const hb_glyph_info_t *ginfo, unsigned glen,
                                unsigned run_len, int *out_gid, int *out_start, int *out_end) {
    int count = 0;
    // Clusters are non-decreasing, so one forward scan finds each glyph's end
    unsigned j = 0;
    for (unsigned gi = 0; gi < glen; gi++) {
        unsigned start = ginfo[gi].cluster;
        if (j < gi + 1) j = gi + 1;
        unsigned end = run_len;
        while (j < glen && ginfo[j].cluster <= start) j++;
        if (j < glen) end = ginfo[j].cluster;
        if (start >= run_len) continue;
        if (end <= start) end = start + 1;
        if (end > run_len) end = run_len;
        out_gid[count] = (int)ginfo[gi].codepoint;
        out_start[count] = (int)start;
        out_end[count] = (int)end;
        count++;
    }
    return count;
}

// A cell can participate in a shaped run: printable, narrow, unselected, and
// present in the primary face (other code points fall back to per-cell
// rendering, e.g. CJK via font fallback).
static int shapable_cell(int r, int c, Cell *out) {
    *out = get_cell(r, c);
    if (out->flags & (FLAG_WIDE | FLAG_WIDE_DUMMY)) return 0;
    if (out->codepoint < 32) return 0;
    if (is_selected(r, c)) return 0;  // selection overrides colors; render per-cell
    if (!ft_face || FT_Get_Char_Index(ft_face, out->codepoint) == 0) return 0;
    return 1;
}

static uint32_t cell_eff_fg(const Cell *cell) {
    return (cell->flags & FLAG_INVERSE) ? cell->bg : cell->fg;
}

static uint32_t cell_eff_bg(const Cell *cell) {
    return (cell->flags & FLAG_INVERSE) ? cell->fg : cell->bg;
}

// --- Cursor trail animation (ported from kitty/kitty/cursor_trail.c) ---
// When the cursor jumps, a quad of afterimage corners chases the new cursor
// rect with exponential ease-out. Each corner moves toward its target corner
// at a speed proportional to its distance, with per-corner decay interpolated
// by how aligned the corner is with the cursor's movement direction (corners
// closer to the cursor center move faster).

typedef struct {
    int prev_edge_valid;
    int last_x0, last_y0, last_x1, last_y1; // last-seen cursor rect (the target)
    float cx[4], cy[4];                      // trailing corners: 0=TR 1=BR 2=BL 3=TL
    int active;                              // trail currently animating
    int has_pending;                         // move awaiting the settle threshold
    int pend_x0, pend_y0, pend_x1, pend_y1;
    uint64_t pend_since_us;
    float opacity;                           // 0..1 trail visibility
    uint64_t updated_at_us;
    int needs_render;                        // draw the quad this frame
    int prev_needs_render;                   // drew the quad last frame (kitty
                                             // renders one extra frame after
                                             // settling so the final quad is
                                             // overwritten, not popped)
} CursorTrail;

static CursorTrail cursor_trail_state;
// Rows whose pixels[] may still hold a quad from the last drawn trail frame.
// When the trail stops, those rows must be re-rendered or the quad is a ghost.
static int trail_ghost_r0 = -1, trail_ghost_r1 = -1;

static void trail_clear_ghosts(void) {
    if (trail_ghost_r0 >= 0 && dirty) {
        for (int rr = trail_ghost_r0; rr <= trail_ghost_r1 && rr < rows; rr++) {
            if (rr >= 0 && rr < dirty_cap) dirty[rr] = 1;
        }
    }
    trail_ghost_r0 = trail_ghost_r1 = -1;
}

static void cursor_trail_reset(void) {
    trail_clear_ghosts();
    memset(&cursor_trail_state, 0, sizeof(cursor_trail_state));
}

// Gamma-correct alpha blend of one pixel (matches blit_glyph_alpha's math)
static uint32_t trail_blend_pixel(uint32_t fg, uint32_t dst, float alpha) {
    uint32_t a = (uint32_t)(alpha * 255.0f);
    if (a >= 255) return fg;
    if (a == 0) return dst;
    uint32_t fr = (fg >> 16) & 0xFF, fgc = (fg >> 8) & 0xFF, fb = fg & 0xFF;
    uint32_t dr = (dst >> 16) & 0xFF, dgc = (dst >> 8) & 0xFF, db = dst & 0xFF;
    uint32_t lin_r = ((uint32_t)srgb_to_linear_lut[fr] * a + (uint32_t)srgb_to_linear_lut[dr] * (255 - a)) / 255;
    uint32_t lin_g = ((uint32_t)srgb_to_linear_lut[fgc] * a + (uint32_t)srgb_to_linear_lut[dgc] * (255 - a)) / 255;
    uint32_t lin_b = ((uint32_t)srgb_to_linear_lut[fb] * a + (uint32_t)srgb_to_linear_lut[db] * (255 - a)) / 255;
    return (linear_to_srgb_lut[lin_r] << 16) | (linear_to_srgb_lut[lin_g] << 8) | linear_to_srgb_lut[lin_b];
}

// Advance the trail one frame. Returns 1 when the quad should be drawn.
// x0,y0,x1,y1 = current cursor rect in pixels; the trail chases it.
static int cursor_trail_update(CursorTrail *ct, int x0, int y0, int x1, int y1,
                               uint64_t now_us, int threshold_ms,
                               float decay_fast, float decay_slow,
                               int char_w, int char_h, int cursor_visible) {
    float dt = ct->updated_at_us ? (float)(now_us - ct->updated_at_us) / 1e6f : 0.0f;
    if (dt < 0.0f) dt = 0.0f;
    // Cap the corner step after long stalls so the trail cannot teleport,
    // but generously: kitty uses the full frame delta (it only caps on a
    // window switch), so a busy frame must not make the trail crawl.
    float step_dt = dt > 0.1f ? 0.1f : dt;
    float fade = decay_slow > 0.01f ? decay_slow : 0.4f;

    if (!cursor_visible) {
        ct->opacity -= dt / fade;
        if (ct->opacity < 0.0f) ct->opacity = 0.0f;
        ct->active = 0;
        ct->has_pending = 0;
        ct->prev_edge_valid = 0;
        ct->needs_render = 0;
        ct->prev_needs_render = 0;
        ct->updated_at_us = now_us;
        return 0;
    }

    int rect_changed = !ct->prev_edge_valid ||
                       x0 != ct->last_x0 || y0 != ct->last_y0 ||
                       x1 != ct->last_x1 || y1 != ct->last_y1;

    if (rect_changed) {
        if (!ct->prev_edge_valid) {
            // First observation: corners start on the cursor, no trail
            ct->cx[0] = ct->cx[1] = (float)x1;
            ct->cx[2] = ct->cx[3] = (float)x0;
            ct->cy[0] = ct->cy[3] = (float)y0;
            ct->cy[1] = ct->cy[2] = (float)y1;
        } else if (ct->active) {
            // Already trailing: retarget; corners keep chasing from here
            ct->has_pending = 0;
        } else {
            // Not trailing: wait for the cursor to settle before starting
            ct->has_pending = 1;
            ct->pend_x0 = x0; ct->pend_y0 = y0;
            ct->pend_x1 = x1; ct->pend_y1 = y1;
            ct->pend_since_us = now_us;
        }
        ct->last_x0 = x0; ct->last_y0 = y0;
        ct->last_x1 = x1; ct->last_y1 = y1;
        ct->prev_edge_valid = 1;
    }

    // Accept a pending move once the cursor has held still
    if (ct->has_pending &&
        (int64_t)(now_us - ct->pend_since_us) >= (int64_t)threshold_ms * 1000) {
        ct->has_pending = 0;
        ct->active = 1;
    }

    ct->needs_render = 0;
    if (ct->active) {
        float tx[4], ty[4];
        tx[0] = tx[1] = (float)ct->last_x1;
        tx[2] = tx[3] = (float)ct->last_x0;
        ty[0] = ty[3] = (float)ct->last_y0;
        ty[1] = ty[2] = (float)ct->last_y1;

        float center_x = ((float)ct->last_x0 + ct->last_x1) * 0.5f;
        float center_y = ((float)ct->last_y0 + ct->last_y1) * 0.5f;
        float ex = (float)(ct->last_x1 - ct->last_x0);
        float ey = (float)(ct->last_y1 - ct->last_y0);
        float diag2 = sqrtf(ex * ex + ey * ey) * 0.5f;
        if (diag2 < 1e-6f) diag2 = 1.0f;

        float dx[4], dy[4], dot[4];
        float min_dot = 1e30f, max_dot = -1e30f;
        int any_moving = 0;
        for (int i = 0; i < 4; i++) {
            dx[i] = tx[i] - ct->cx[i];
            dy[i] = ty[i] - ct->cy[i];
            if (fabsf(dx[i]) < 1e-6f && fabsf(dy[i]) < 1e-6f) {
                dx[i] = dy[i] = 0.0f;
                dot[i] = 0.0f;
                continue;
            }
            any_moving = 1;
            float n = sqrtf(dx[i] * dx[i] + dy[i] * dy[i]);
            dot[i] = (dx[i] * (tx[i] - center_x) + dy[i] * (ty[i] - center_y)) /
                     diag2 / (n > 1e-6f ? n : 1.0f);
            if (dot[i] < min_dot) min_dot = dot[i];
            if (dot[i] > max_dot) max_dot = dot[i];
        }

        if (any_moving) {
            for (int i = 0; i < 4; i++) {
                if (dx[i] == 0.0f && dy[i] == 0.0f) continue;
                float decay = (min_dot >= max_dot) ? decay_slow
                            : decay_slow + (decay_fast - decay_slow) *
                              (dot[i] - min_dot) / (max_dot - min_dot);
                if (decay < 0.001f) decay = 0.001f;
                float step = 1.0f - exp2f(-10.0f * step_dt / decay);
                ct->cx[i] += dx[i] * step;
                ct->cy[i] += dy[i] * step;
            }
        }

        ct->opacity += dt / fade;  // kitty: full visibility in decay_slow s
        if (ct->opacity > 1.0f) ct->opacity = 1.0f;

        // Still animating if any corner is more than half a cell from target
        float dx_thresh = (float)char_w * 0.5f;
        float dy_thresh = (float)char_h * 0.5f;
        for (int i = 0; i < 4; i++) {
            if (fabsf(tx[i] - ct->cx[i]) >= dx_thresh ||
                fabsf(ty[i] - ct->cy[i]) >= dy_thresh) {
                ct->needs_render = 1;
                break;
            }
        }
        if (!ct->needs_render) ct->active = 0;  // settled: stop
    } else {
        ct->opacity -= dt / fade;
        if (ct->opacity < 0.0f) ct->opacity = 0.0f;
    }

    ct->updated_at_us = now_us;
    // kitty returns needs_render || needs_render_prev: the frame after the
    // trail settles must still draw the (converged) quad once so it is
    // overwritten cleanly instead of popping out of existence.
    int prev_needs_render = ct->prev_needs_render;
    ct->prev_needs_render = ct->needs_render;
    return ct->needs_render || prev_needs_render;
}

// Scanline-fill the trailing quad with the cursor color at trail opacity
static void draw_cursor_trail_quad(const CursorTrail *ct) {
    if (ct->opacity <= 0.02f) return;
    float min_y = ct->cy[0], max_y = ct->cy[0];
    for (int i = 1; i < 4; i++) {
        if (ct->cy[i] < min_y) min_y = ct->cy[i];
        if (ct->cy[i] > max_y) max_y = ct->cy[i];
    }
    int y_start = (int)floorf(min_y);
    if (y_start < 0) y_start = 0;
    int y_end = (int)ceilf(max_y);
    if (y_end >= win_h) y_end = win_h - 1;
    if (y_end < y_start) return;

    float alpha = ct->opacity;  // kitty: trail_opacity is used at full strength
    uint32_t fg = COLOR_CURSOR;
    // Mask out the current cursor rect: the trail must never tint the cursor
    // itself (kitty trail.slang: opacity *= 1 - in_x * in_y).
    int mask_y0 = ct->last_y0, mask_y1 = ct->last_y1;
    int mask_x0 = ct->last_x0, mask_x1 = ct->last_x1;
    float xs[4];
    for (int y = y_start; y <= y_end; y++) {
        float yc = (float)y + 0.5f;
        int nx = 0;
        for (int i = 0; i < 4; i++) {
            int j = (i + 1) & 3;
            float ey0 = ct->cy[i], ey1 = ct->cy[j];
            if ((ey0 <= yc && ey1 > yc) || (ey1 <= yc && ey0 > yc)) {
                float t = (yc - ey0) / (ey1 - ey0);
                xs[nx++] = ct->cx[i] + t * (ct->cx[j] - ct->cx[i]);
            }
        }
        if (nx < 2) continue;
        // insertion sort (nx is 2 or 4)
        for (int a = 1; a < nx; a++) {
            float v = xs[a];
            int b = a - 1;
            while (b >= 0 && xs[b] > v) { xs[b + 1] = xs[b]; b--; }
            xs[b + 1] = v;
        }
        int row_masked = (y >= mask_y0 && y < mask_y1);
        for (int p = 0; p + 1 < nx; p += 2) {
            int xa = (int)ceilf(xs[p]);
            int xb = (int)floorf(xs[p + 1]);
            if (xa < 0) xa = 0;
            if (xb >= win_w) xb = win_w - 1;
            uint32_t *dst = &pixels[(size_t)y * win_w];
            if (row_masked) {
                // fill [xa, xb] minus [mask_x0, mask_x1)
                int left_end = (xa < mask_x0) ? mask_x0 - 1 : xa - 1;
                if (left_end >= xa) {
                    int le = left_end > xb ? xb : left_end;
                    for (int x = xa; x <= le; x++) dst[x] = trail_blend_pixel(fg, dst[x], alpha);
                }
                int right_start = (xb >= mask_x1) ? mask_x1 : xb + 1;
                if (right_start <= xb) {
                    int rs = right_start < xa ? xa : right_start;
                    for (int x = rs; x <= xb; x++) dst[x] = trail_blend_pixel(fg, dst[x], alpha);
                }
            } else {
                for (int x = xa; x <= xb; x++) {
                    dst[x] = trail_blend_pixel(fg, dst[x], alpha);
                }
            }
        }
    }
}

// Advance the cursor trail once per main-loop iteration. Runs outside
// render_frame so output bursts (sync_update early-returns) cannot stall
// the animation, and so ghost-row cleanup happens even when no frame
// renders.
static void cursor_trail_tick(void) {
    int cur_cx = live_term.cursor_x;
    int cur_cy = live_term.cursor_y;
    // Blink must NOT gate the trail: kitty keys only off the cursor
    // visibility mode (mDECTCEM), so a blinking cursor never cuts the
    // trail short or resets it mid-animation.
    int cur_visible = live_term.cursor_visible;
    if (cursor_trail_ms <= 0 || replay_mode || !cur_visible || scroll_offset != 0 ||
        cur_cx < 0 || cur_cy < 0 || cur_cx >= cols || cur_cy >= rows) {
        cursor_trail_frame_active = 0;
        trail_clear_ghosts();
        if (cursor_trail_state.prev_edge_valid) cursor_trail_reset();
        return;
    }
    int eff_style = (cursor_style == 0) ? default_cursor_style : cursor_style;
    int cell_x0 = padding_x + cur_cx * char_w;
    int cell_y0 = padding_y + cur_cy * char_h;
    int cx0, cy0, cx1, cy1;
    if (eff_style == 5 || eff_style == 6) {          // beam
        cx0 = cell_x0; cy0 = cell_y0;
        cx1 = cell_x0 + 2; cy1 = cell_y0 + char_h;
    } else if (eff_style == 3 || eff_style == 4) {  // underline
        cx0 = cell_x0; cy0 = cell_y0 + char_h - 2;
        cx1 = cell_x0 + char_w; cy1 = cell_y0 + char_h;
    } else {                                          // block
        cx0 = cell_x0; cy0 = cell_y0;
        cx1 = cell_x0 + char_w; cy1 = cell_y0 + char_h;
    }
    int tr_draw = cursor_trail_update(&cursor_trail_state, cx0, cy0, cx1, cy1,
                                      get_time_us(), cursor_trail_ms,
                                      cursor_trail_decay_fast, cursor_trail_decay_slow,
                                      char_w, char_h, 1);
    // Keep the loop fast while the trail is pending too, so it starts on
    // time instead of waiting out the idle 20ms poll.
    cursor_trail_frame_active = tr_draw || cursor_trail_state.has_pending;
    if (tr_draw) {
        float min_y = cursor_trail_state.cy[0], max_y = cursor_trail_state.cy[0];
        for (int i = 1; i < 4; i++) {
            if (cursor_trail_state.cy[i] < min_y) min_y = cursor_trail_state.cy[i];
            if (cursor_trail_state.cy[i] > max_y) max_y = cursor_trail_state.cy[i];
        }
        int r0 = ((int)floorf(min_y) - padding_y) / char_h;
        int r1 = ((int)ceilf(max_y) - padding_y) / char_h;
        if (r0 < 0) r0 = 0;
        if (r1 >= rows) r1 = rows - 1;
        for (int rr = r0; rr <= r1; rr++) {
            if (rr < dirty_cap) dirty[rr] = 1;
        }
        // UNION of every row swept by a quad this episode, not just the last
        // frame's extent: corners converge as they chase, so an early wide
        // quad blends onto rows that later narrower frames never re-mark.
        // Replacing the range here orphans those blends as permanent
        // afterimages (worst after long jumps, where initial quads are widest).
        if (trail_ghost_r0 < 0 || r0 < trail_ghost_r0) trail_ghost_r0 = r0;
        if (r1 > trail_ghost_r1) trail_ghost_r1 = r1;
    } else {
        // Trail settled (or never started): clean the rows the last drawn
        // quad touched, or they keep the quad as a ghost
        trail_clear_ghosts();
    }
}

// ---- presentation pacing -------------------------------------------------
// During PTY bursts both event loops used to render + blit once per 4KB
// chunk: dozens of tiny X server round-trips (or Wayland commits) per frame
// window, which serialized against input handling and felt janky. Blits are
// now capped at ~125fps while data keeps arriving; dirty rows accumulate in
// the meantime, so nothing is lost by deferring. When no more PTY data is
// pending we render immediately, so keystroke echo and the final chunk never
// wait on the pacing window.
// Minimum interval between blits during bursts. The original jank fix used
// 8ms, which added up to 8ms of echo latency to every render while output or
// key-repeat was flowing; halved here (still caps blit storms at ~250fps).
// Override with GOATTY_RENDER_PACING_US (0 disables pacing entirely and
// restores per-chunk blitting).
#define RENDER_MIN_INTERVAL_US 4000
static uint64_t render_min_interval_us = RENDER_MIN_INTERVAL_US;
static uint64_t last_blit_us = 0;   // stamped whenever pixels actually reach the screen

static int render_pacing_allows(void) {
    if (get_time_us() - last_blit_us >= render_min_interval_us) return 1;
    struct pollfd pfd;
    pfd.fd = pty_master;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) return 0;
    return 1;
}

static void render_frame(void) {
    if (!replay_mode && in_sync_update) {
        uint64_t now = get_time_us();
        if (now - sync_update_start_us < 100000ULL) {
            return;
        }
        in_sync_update = 0;
    }

    int cur_cx = replay_mode ? replay_term.cursor_x : live_term.cursor_x;
    int cur_cy = replay_mode ? replay_term.cursor_y : live_term.cursor_y;

    if (cur_cx != prev_cursor_x || cur_cy != prev_cursor_y) {
        if (prev_cursor_y >= 0 && prev_cursor_y < rows) dirty[prev_cursor_y] = 1;
        if (cur_cy >= 0 && cur_cy < rows) dirty[cur_cy] = 1;
        prev_cursor_x = cur_cx;
        prev_cursor_y = cur_cy;
    }

    int rendered_any = 0;
    int min_dirty_y = win_h;
    int max_dirty_y = 0;

    for (int r = 0; r < rows; r++) {
        // Rows past dirty_cap (only possible if a reflow realloc failed)
        // are treated as always-dirty: conservative, never OOB.
        if (!dirty_all && (r >= dirty_cap || !dirty[r])) continue;
        if (r < dirty_cap) dirty[r] = 0;
        // foot-style draw-time damage record: this row's pixels are new since
        // the last commit. Recorded exactly where drawing happens, so the set
        // wayland_present() copies/damages cannot miss a drawn row.
        if (rendered_rows && r < rendered_rows_cap) {
            if (!rendered_rows[r]) rendered_since_commit++;
            rendered_rows[r] = 1;
        } else {
            present_force_full = 1;   // row beyond indexable cap: force full frame
        }
        rendered_any = 1;

        int cell_y0 = padding_y + r * char_h;
        int y_end = cell_y0 + char_h;
        if (cell_y0 < min_dirty_y) min_dirty_y = (cell_y0 >= 0) ? cell_y0 : 0;
        if (y_end > max_dirty_y) max_dirty_y = (y_end <= win_h) ? y_end : win_h;

        // Check if this is the bottom line and we are in Replay Mode (Scrubber HUD banner!)
        int is_hud_line = (replay_mode && r == rows - 1);

        for (int y = 0; y < char_h; y++) {
            int py = cell_y0 + y;
            if (py >= win_h) break;
            if (py < 0) continue;
            uint32_t *dst = &pixels[py * win_w];
            for (int x = 0; x < win_w; x++) {
                dst[x] = is_hud_line ? COLOR_HUD_BG : COLOR_BG;
            }
        }

        if (is_hud_line) {
            // Render Scrubber HUD Banner
            char hud_text[256];
            if (hud_message[0] != '\0') {
                snprintf(hud_text, sizeof(hud_text), " %.200s [Any key to continue]", hud_message);
            } else {
                int total_s = 0, curr_s = 0;
                if (flight_count > 0) {
                    int start_idx = (flight_total_recorded >= MAX_FLIGHT_CHUNKS) ? flight_head : 0;
                    uint64_t base_ts = flight_log[start_idx].ts_us;
                    int cur_idx = (flight_total_recorded >= MAX_FLIGHT_CHUNKS) ?
                                  (flight_head - flight_count + replay_chunk_idx + MAX_FLIGHT_CHUNKS * 2) % MAX_FLIGHT_CHUNKS : replay_chunk_idx;
                    int last_idx = (flight_total_recorded >= MAX_FLIGHT_CHUNKS) ?
                                   (flight_head - 1 + MAX_FLIGHT_CHUNKS) % MAX_FLIGHT_CHUNKS : flight_count - 1;

                    curr_s = (flight_log[cur_idx].ts_us - base_ts) / 1000000ULL;
                    total_s = (flight_log[last_idx].ts_us - base_ts) / 1000000ULL;
                }
                snprintf(hud_text, sizeof(hud_text),
                         " REPLAY [%02d:%02d / %02d:%02d] (Chunk %d/%d)  [<-/->: Scrub | Home/End | e: Export .cast | Esc: Live] ",
                         curr_s / 60, curr_s % 60, total_s / 60, total_s % 60,
                         replay_chunk_idx + 1, flight_count);
            }

            for (size_t c = 0; c < strlen(hud_text) && (int)c < cols; c++) {
                CachedGlyph *g = get_glyph((unsigned char)hud_text[c], 0);
                if (g && g->bitmap) {
                    int cell_x0 = padding_x + c * char_w;
                    int base_y = cell_y0 + ascender_px;
                    int gx = cell_x0 + g->left;
                    int gy = base_y - g->top;

                    for (int row = 0; row < g->height; row++) {
                        int py = gy + row;
                        if (py < 0 || py >= win_h) continue;
                        uint8_t *src_row = &g->bitmap[row * g->width];
                        uint32_t *dst_row = &pixels[py * win_w];

                        for (int col = 0; col < g->width; col++) {
                            int px = gx + col;
                            if (px < 0 || px >= win_w) continue;
                            uint32_t alpha = src_row[col];
                            if (alpha > 128) {
                                dst_row[px] = COLOR_HUD_FG;
                            }
                        }
                    }
                }
            }
            continue;
        }

        // Pass 1: Render backgrounds, selection, and block cursor for all cells in row r
        for (int c = 0; c < cols; c++) {
            Cell cell = get_cell(r, c);
            if (cell.flags & FLAG_WIDE_DUMMY) {
                continue;
            }

            int span_w = (cell.flags & FLAG_WIDE) ? (char_w * 2) : char_w;
            int cur_visible = replay_mode ? 1 : (live_term.cursor_visible && (!cursor_blink_enabled || cursor_blink_state));
            int is_cursor = (!replay_mode && cur_visible && scroll_offset == 0 && r == cur_cy && c == cur_cx);
            int selected = is_selected(r, c);

            uint32_t bg = cell.bg;
            if (cell.flags & FLAG_INVERSE) {
                bg = cell.fg;
            }
            if (selected) {
                bg = COLOR_SEL_BG;
            }

            int eff_style = (cursor_style == 0) ? default_cursor_style : cursor_style;
            int draw_bar_cursor = (is_cursor && (eff_style == 5 || eff_style == 6));
            int draw_underline_cursor = (is_cursor && (eff_style == 3 || eff_style == 4));
            if (is_cursor && !draw_bar_cursor && !draw_underline_cursor) {
                bg = COLOR_CURSOR;
            }

            int cell_x0 = padding_x + c * char_w;

            if (bg != COLOR_BG || is_cursor || selected) {
                for (int y = 0; y < char_h; y++) {
                    int py = cell_y0 + y;
                    if (py >= win_h) break;
                    if (py < 0) continue;
                    for (int x = 0; x < span_w; x++) {
                        int px = cell_x0 + x;
                        if (px >= 0 && px < win_w) {
                            pixels[py * win_w + px] = bg;
                        }
                    }
                }
            }
        }

        // Pass 2: Render all glyphs, underlines, and cursor overlays on top of backgrounds
        // Shaped runs (ligatures) are rendered first; cells consumed by a
        // shaped glyph keep their underline/cursor treatment but skip the
        // individual glyph.
        char shaped_consumed[cols];
        memset(shaped_consumed, 0, (size_t)cols);
        if (hb_font && ft_face) {
            int c0 = 0;
            while (c0 < cols) {
                Cell cell;
                if (!shapable_cell(r, c0, &cell)) { c0++; continue; }
                uint32_t run_fg = cell_eff_fg(&cell);
                uint32_t run_bg = cell_eff_bg(&cell);
                uint32_t cps[512];
                int n = 0, c1 = c0;
                while (c1 < cols && n < 512) {
                    Cell cc;
                    if (!shapable_cell(r, c1, &cc)) break;
                    if (cell_eff_fg(&cc) != run_fg || cell_eff_bg(&cc) != run_bg) break;
                    cps[n++] = cc.codepoint;
                    c1++;
                }
                if (n == 0) { c0++; continue; }
                hb_buffer_t *hbuf = hb_buffer_create();
                if (hbuf) {
                    hb_buffer_add_codepoints(hbuf, cps, (unsigned)n, 0, (unsigned)n);
                    // HarfBuzz >= 15 no longer infers direction/script from the
                    // text; without this hb_shape() silently no-ops and the
                    // "gids" come back as the raw codepoints (kitty calls the
                    // same guess before shaping).
                    hb_buffer_guess_segment_properties(hbuf);
                    hb_shape(hb_font, hbuf, NULL, 0);
                    unsigned glen = 0;
                    hb_glyph_info_t *ginfo = hb_buffer_get_glyph_infos(hbuf, &glen);
                    // Belt and suspenders: a buffer still in UNICODE mode means
                    // shaping did not happen; its codepoints are not gids.
                    if (ginfo && glen > 0 && glen <= 2048 &&
                        hb_buffer_get_content_type(hbuf) == HB_BUFFER_CONTENT_TYPE_GLYPHS) {
                        int gids[2048], starts[2048], ends[2048];
                        int mapped = term_ligature_ranges(ginfo, glen, (unsigned)n, gids, starts, ends);
                        for (int gi = 0; gi < mapped; gi++) {
                            int start = starts[gi], end = ends[gi];
                            ShapedGlyph *g = get_shaped_glyph((uint32_t)gids[gi]);
                            if (!g || !g->bitmap) continue;  // per-cell path covers it
                            int cell_x0 = padding_x + (c0 + start) * char_w;
                            int base_y = padding_y + r * char_h + ascender_px;
                            blit_glyph_alpha(g->bitmap, g->width, g->height,
                                             cell_x0 + g->left, base_y - g->top, run_fg);
                            for (int cc = start; cc < end && cc < n; cc++) {
                                shaped_consumed[c0 + cc] = 1;
                            }
                        }
                    }
                    hb_buffer_destroy(hbuf);
                }
                c0 = c1;
            }
        }
        for (int c = 0; c < cols; c++) {
            Cell cell = get_cell(r, c);
            if (cell.flags & FLAG_WIDE_DUMMY) {
                continue;
            }

            int span_w = (cell.flags & FLAG_WIDE) ? (char_w * 2) : char_w;
            int cur_visible = replay_mode ? 1 : (live_term.cursor_visible && (!cursor_blink_enabled || cursor_blink_state));
            int is_cursor = (!replay_mode && cur_visible && scroll_offset == 0 && r == cur_cy && c == cur_cx);
            int selected = is_selected(r, c);

            uint32_t fg = cell.fg;
            if (cell.flags & FLAG_INVERSE) {
                fg = cell.bg;
            }
            if (selected) {
                fg = COLOR_SEL_FG;
            }

            int eff_style = (cursor_style == 0) ? default_cursor_style : cursor_style;
            int draw_bar_cursor = (is_cursor && (eff_style == 5 || eff_style == 6));
            int draw_underline_cursor = (is_cursor && (eff_style == 3 || eff_style == 4));
            if (is_cursor && !draw_bar_cursor && !draw_underline_cursor) {
                fg = COLOR_BG;
            }

            int cell_x0 = padding_x + c * char_w;

            if (cell.codepoint > 32 && !shaped_consumed[c]) {
                int is_bold = (cell.flags & FLAG_BOLD) && ft_face_bold;
                CachedGlyph *g = get_glyph(cell.codepoint, is_bold);
                if (g && g->bitmap) {
                    int base_y = cell_y0 + ascender_px;
                    int gx = cell_x0 + g->left;
                    int gy = base_y - g->top;

                    if (g->is_color) {
                        const uint32_t *src_pixels = (const uint32_t *)g->bitmap;
                        for (int row = 0; row < g->height; row++) {
                            int py = gy + row;
                            if (py < 0 || py >= win_h) continue;
                            uint32_t *dst_row = &pixels[py * win_w];

                            for (int col = 0; col < g->width; col++) {
                                int px = gx + col;
                                if (px < 0 || px >= win_w) continue;
                                uint32_t col_val = src_pixels[row * g->width + col];
                                uint32_t alpha = (col_val >> 24) & 0xFF;
                                if (alpha == 0) continue;

                                if (alpha == 255) {
                                    dst_row[px] = col_val & 0x00FFFFFF;
                                } else {
                                    uint32_t orig = dst_row[px];
                                    uint32_t sr = (col_val >> 16) & 0xFF;
                                    uint32_t sg = (col_val >> 8) & 0xFF;
                                    uint32_t sb = col_val & 0xFF;
                                    uint32_t dr = (orig >> 16) & 0xFF;
                                    uint32_t dg = (orig >> 8) & 0xFF;
                                    uint32_t db = orig & 0xFF;

                                    uint32_t nr = (sr * alpha + dr * (255 - alpha)) / 255;
                                    uint32_t ng = (sg * alpha + dg * (255 - alpha)) / 255;
                                    uint32_t nb = (sb * alpha + db * (255 - alpha)) / 255;

                                    dst_row[px] = (nr << 16) | (ng << 8) | nb;
                                }
                            }
                        }
                    } else {
                        blit_glyph_alpha(g->bitmap, g->width, g->height, gx, gy, fg);
                    }
                }
            }

            if (cell.flags & FLAG_UNDERLINE) {
                int py = cell_y0 + char_h - 2;
                if (py >= 0 && py < win_h) {
                    for (int x = 0; x < span_w; x++) {
                        int px = cell_x0 + x;
                        if (px >= 0 && px < win_w) {
                            pixels[py * win_w + px] = fg;
                        }
                    }
                }
            }

            if (draw_bar_cursor) {
                for (int y = 0; y < char_h; y++) {
                    int py = cell_y0 + y;
                    if (py >= 0 && py < win_h) {
                        for (int bx = 0; bx < 2; bx++) {
                            int px = cell_x0 + bx;
                            if (px >= 0 && px < win_w) {
                                pixels[py * win_w + px] = COLOR_CURSOR;
                            }
                        }
                    }
                }
            } else if (draw_underline_cursor) {
                for (int uy = char_h - 2; uy < char_h; uy++) {
                    int py = cell_y0 + uy;
                    if (py >= 0 && py < win_h) {
                        for (int x = 0; x < span_w; x++) {
                            int px = cell_x0 + x;
                            if (px >= 0 && px < win_w) {
                                pixels[py * win_w + px] = COLOR_CURSOR;
                            }
                        }
                    }
                }
            }
        }
    }

    if (cursor_trail_state.needs_render && cursor_trail_state.opacity > 0.02f) {
        draw_cursor_trail_quad(&cursor_trail_state);
    }

    if (dirty_all) {
        int top_h = padding_y;
        int bot_y = padding_y + rows * char_h;
        for (int y = 0; y < top_h && y < win_h; y++) {
            for (int x = 0; x < win_w; x++) {
                pixels[y * win_w + x] = COLOR_BG;
            }
        }
        if (bot_y < win_h && bot_y >= 0) {
            for (int y = bot_y; y < win_h; y++) {
                for (int x = 0; x < win_w; x++) {
                    pixels[y * win_w + x] = COLOR_BG;
                }
            }
        }
        int left_w = padding_x;
        int right_x = padding_x + cols * char_w;
        for (int y = top_h; y < bot_y && y < win_h; y++) {
            for (int x = 0; x < left_w && x < win_w; x++) {
                pixels[y * win_w + x] = COLOR_BG;
            }
            if (right_x < win_w && right_x >= 0) {
                for (int x = right_x; x < win_w; x++) {
                    pixels[y * win_w + x] = COLOR_BG;
                }
            }
        }
        min_dirty_y = 0;
        max_dirty_y = win_h;
        rendered_any = 1;
        present_force_full = 1;   // padding repaint covers rows no band names
        dirty_all = 0;
    }

    if (rendered_any && max_dirty_y > min_dirty_y) {
#if defined(USE_WAYLAND)
        // Wayland needs nothing here: wayland_present() copies and damages
        // from rendered_rows[], recorded at draw time above.
        if (!use_wayland)
#endif
        {
            blit_subimage(0, min_dirty_y, 0, min_dirty_y, win_w, max_dirty_y - min_dirty_y);
            XFlush(dpy);
            last_blit_us = get_time_us();
        }
    }
}

static char *resolve_font_path(const char *pattern_str, int check_family_match, int *face_index) {
    if (face_index) *face_index = 0;
    if (!pattern_str || !*pattern_str) return NULL;

    FcPattern *pat = NULL;
    if (strchr(pattern_str, ':')) {
        pat = FcNameParse((const FcChar8 *)pattern_str);
    } else {
        pat = FcPatternCreate();
        if (pat) {
            FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)pattern_str);
        }
    }
    if (!pat) return NULL;

    int existing_spacing = -1;
    if (FcPatternGetInteger(pat, FC_SPACING, 0, &existing_spacing) != FcResultMatch) {
        FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    }
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult result;
    FcPattern *match = FcFontMatch(NULL, pat, &result);
    char *path = NULL;
    if (match) {
        int family_ok = 1;
        if (check_family_match) {
            family_ok = 0;
            char base_pat[128] = {0};
            strncpy(base_pat, pattern_str, sizeof(base_pat) - 1);
            char *colon = strchr(base_pat, ':');
            if (colon) *colon = '\0';
            char *pbe = base_pat + strlen(base_pat) - 1;
            while (pbe >= base_pat && (*pbe == ' ' || *pbe == '\t')) { *pbe = '\0'; pbe--; }

            char first_word[64] = {0};
            sscanf(base_pat, "%63s", first_word);

            FcChar8 *family = NULL;
            for (int i = 0; FcPatternGetString(match, FC_FAMILY, i, &family) == FcResultMatch; i++) {
                if (family) {
                    if (strcasestr((const char *)family, base_pat) != NULL ||
                        strcasestr(base_pat, (const char *)family) != NULL) {
                        family_ok = 1;
                        break;
                    }
                    if (first_word[0] && strlen(first_word) >= 3 &&
                        strcasestr((const char *)family, first_word) != NULL) {
                        family_ok = 1;
                        break;
                    }
                }
            }
        }
        int spacing = -1;
        if (FcPatternGetInteger(match, FC_SPACING, 0, &spacing) == FcResultMatch) {
            if (spacing == FC_PROPORTIONAL) {
                family_ok = 0;
            }
        }
        if (family_ok) {
            FcChar8 *file = NULL;
            if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file) {
                path = strdup((const char *)file);
            }
            if (face_index) {
                int idx = 0;
                if (FcPatternGetInteger(match, FC_INDEX, 0, &idx) == FcResultMatch) {
                    *face_index = idx;
                }
            }
        }
        FcPatternDestroy(match);
    }
    FcPatternDestroy(pat);
    return path;
}


static uint32_t parse_hex_color(const char *s, uint32_t default_val) {
    if (!s) return default_val;
    while (*s && (*s == ' ' || *s == '\t' || *s == '"' || *s == '\'')) s++;
    if (*s == '#') s++;
    char hex[7] = {0};
    int len = 0;
    while (len < 6 && ((s[len] >= '0' && s[len] <= '9') ||
                       (s[len] >= 'a' && s[len] <= 'f') ||
                       (s[len] >= 'A' && s[len] <= 'F'))) {
        hex[len] = s[len];
        len++;
    }
    if (len == 6) {
        return (uint32_t)strtoul(hex, NULL, 16);
    } else if (len == 3) {
        char full[7] = {hex[0], hex[0], hex[1], hex[1], hex[2], hex[2], '\0'};
        return (uint32_t)strtoul(full, NULL, 16);
    }
    return default_val;
}

static int resolve_config_path(char *out_path, size_t max_len) {
    if (!out_path || max_len == 0) return 0;
    out_path[0] = '\0';

    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];

    // Try goatty config first, then fall back to dwmterm for backward compatibility
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/goatty/config", xdg);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/dwmterm/config", xdg);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/goatty/config", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/.config/dwmterm/config", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }
    return 0;
}

static void load_config_from_file(const char *config_path) {
    if (!config_path || !*config_path) return;
    FILE *f = fopen(config_path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\0') continue;

        // Strip trailing inline comments outside of quotes
        char in_quote = '\0';
        for (char *c = p; *c; c++) {
            if (in_quote) {
                if (*c == in_quote) in_quote = '\0';
            } else {
                if (*c == '"' || *c == '\'') {
                    in_quote = *c;
                } else if (*c == '#' || *c == ';') {
                    *c = '\0';
                    break;
                }
            }
        }

        // Trim trailing whitespace from stripped line
        char *pe = p + strlen(p) - 1;
        while (pe >= p && (*pe == ' ' || *pe == '\t' || *pe == '\n' || *pe == '\r')) { *pe = '\0'; pe--; }
        if (*p == '\0') continue;

        char key[64] = {0};
        char val[128] = {0};
        char *sep = strpbrk(p, "=:");
        if (sep) {
            size_t klen = (size_t)(sep - p);
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, p, klen);
            key[klen] = '\0';
            char *ke = key + strlen(key) - 1;
            while (ke >= key && (*ke == ' ' || *ke == '\t')) { *ke = '\0'; ke--; }

            char *v = sep + 1;
            while (*v == ' ' || *v == '\t') v++;
            snprintf(val, sizeof(val), "%s", v);
            char *ve = val + strlen(val) - 1;
            while (ve >= val && (*ve == ' ' || *ve == '\t' || *ve == '\n' || *ve == '\r')) { *ve = '\0'; ve--; }
        } else {
            if (sscanf(p, "%63s %127s", key, val) != 2) continue;
        }

        // Strip surrounding quotes from val
        char *clean_val = val;
        while (*clean_val == '"' || *clean_val == '\'') clean_val++;
        char *cve = clean_val + strlen(clean_val) - 1;
        while (cve >= clean_val && (*cve == '"' || *cve == '\'')) { *cve = '\0'; cve--; }

        if (strcasecmp(key, "font_size") == 0 || strcasecmp(key, "fontsize") == 0 || strcasecmp(key, "size") == 0) {
            int sz = atoi(clean_val);
            if (sz >= 6 && sz <= 72) {
                font_pt = sz;
                default_font_pt = sz;
            }
        } else if (strcasecmp(key, "font_family") == 0 || strcasecmp(key, "font") == 0 || strcasecmp(key, "fontfamily") == 0 || strcasecmp(key, "font_name") == 0) {
            if (clean_val[0]) {
                snprintf(config_font_family, sizeof(config_font_family), "%s", clean_val);
            }
        } else if (strcasecmp(key, "cols") == 0 || strcasecmp(key, "columns") == 0) {
            int c = atoi(clean_val);
            if (c >= 20 && c <= 500) cols = c;
        } else if (strcasecmp(key, "rows") == 0 || strcasecmp(key, "lines") == 0) {
            int r = atoi(clean_val);
            if (r >= 4 && r <= 200) rows = r;
        } else if (strcasecmp(key, "padding") == 0 || strcasecmp(key, "pad") == 0) {
            int p = atoi(clean_val);
            if (p >= 0 && p <= 100) {
                padding = p;
                padding_x = p;
                padding_y = p;
                padding_user_set = 1;
            }
        } else if (strcasecmp(key, "padding_x") == 0 || strcasecmp(key, "padding-x") == 0 ||
                   strcasecmp(key, "window-padding-x") == 0 || strcasecmp(key, "window_padding_x") == 0) {
            int p = atoi(clean_val);
            if (p >= 0 && p <= 100) { padding_x = p; padding_user_set = 1; }
        } else if (strcasecmp(key, "padding_y") == 0 || strcasecmp(key, "padding-y") == 0 ||
                   strcasecmp(key, "window-padding-y") == 0 || strcasecmp(key, "window_padding_y") == 0) {
            int p = atoi(clean_val);
            if (p >= 0 && p <= 100) { padding_y = p; padding_user_set = 1; }
        } else if (strcasecmp(key, "cursor_style") == 0 || strcasecmp(key, "cursor-style") == 0 ||
                   strcasecmp(key, "cursor_shape") == 0 || strcasecmp(key, "cursorshape") == 0) {
            if (strcasecmp(clean_val, "bar") == 0 || strcasecmp(clean_val, "beam") == 0 || strcasecmp(clean_val, "line") == 0) {
                cursor_style = 6;
                default_cursor_style = 6;
            } else if (strcasecmp(clean_val, "block") == 0) {
                cursor_style = 2;
                default_cursor_style = 2;
            } else if (strcasecmp(clean_val, "underline") == 0) {
                cursor_style = 4;
                default_cursor_style = 4;
            }
        } else if (strcasecmp(key, "cursor_trail") == 0 || strcasecmp(key, "cursor-trail") == 0) {
            cursor_trail_ms = atoi(clean_val);
            if (cursor_trail_ms < 0) cursor_trail_ms = 0;
        } else if (strcasecmp(key, "cursor_trail_decay") == 0 ||
                   strcasecmp(key, "cursor-trail-decay") == 0) {
            float fast = 0.1f, slow = 0.4f;
            if (sscanf(clean_val, "%f %f", &fast, &slow) == 2 &&
                fast > 0.001f && slow >= fast) {
                cursor_trail_decay_fast = fast;
                cursor_trail_decay_slow = slow;
            }
        } else if (strcasecmp(key, "cursor_blink") == 0 || strcasecmp(key, "cursor-blink") == 0 ||
                   strcasecmp(key, "cursor-style-blink") == 0 || strcasecmp(key, "cursor_style_blink") == 0) {
            if (strcasecmp(clean_val, "true") == 0 || strcasecmp(clean_val, "1") == 0 ||
                strcasecmp(clean_val, "yes") == 0 || strcasecmp(clean_val, "on") == 0) {
                cursor_blink_enabled = 1;
                default_cursor_blink = 1;
            } else if (strcasecmp(clean_val, "false") == 0 || strcasecmp(clean_val, "0") == 0 ||
                       strcasecmp(clean_val, "no") == 0 || strcasecmp(clean_val, "off") == 0) {
                cursor_blink_enabled = 0;
                default_cursor_blink = 0;
            }
        } else if (strcasecmp(key, "keybind") == 0 || strcasecmp(key, "keybinding") == 0 || strcasecmp(key, "bind") == 0) {
            parse_keybind_line(clean_val);
        } else if (strcasecmp(key, "alt_screen_wheel_arrows") == 0 ||
                   strcasecmp(key, "wheel_alt_screen_arrows") == 0) {
            alt_screen_wheel_arrows = (strcasecmp(clean_val, "true") == 0 || strcasecmp(clean_val, "1") == 0 ||
                                       strcasecmp(clean_val, "yes") == 0 || strcasecmp(clean_val, "on") == 0);
        } else if (strcasecmp(key, "shell_integration") == 0 || strcasecmp(key, "shell-integration") == 0) {
            shell_integration = (strcasecmp(clean_val, "true") == 0 || strcasecmp(clean_val, "1") == 0 ||
                                 strcasecmp(clean_val, "yes") == 0 || strcasecmp(clean_val, "enabled") == 0);
        } else if (strcasecmp(key, "hinting") == 0) {
            if (strcasecmp(clean_val, "none") == 0 || strcasecmp(clean_val, "0") == 0 ||
                strcasecmp(clean_val, "false") == 0) {
                hinting_mode = 0;
            } else if (strcasecmp(clean_val, "light") == 0 || strcasecmp(clean_val, "1") == 0) {
                hinting_mode = 1;
            } else if (strcasecmp(clean_val, "full") == 0 || strcasecmp(clean_val, "2") == 0 ||
                       strcasecmp(clean_val, "true") == 0) {
                hinting_mode = 2;
            }
        } else if (strcasecmp(key, "opacity") == 0 || strcasecmp(key, "background_opacity") == 0 ||
                   strcasecmp(key, "background-opacity") == 0 || strcasecmp(key, "alpha") == 0) {
            double op = atof(clean_val);
            if (op > 0.0 && op <= 1.0) window_opacity = op;
        } else if (strcasecmp(key, "scrollback") == 0 || strcasecmp(key, "scrollback_lines") == 0 ||
                   strcasecmp(key, "history") == 0 || strcasecmp(key, "max_history") == 0 ||
                   strcasecmp(key, "history_lines") == 0) {
            int sb = atoi(clean_val);
            if (sb >= 256) {
                if (sb > MAX_HIST_CAP) sb = MAX_HIST_CAP;
                hist_max = sb;
            }
        } else if (strcasecmp(key, "debug_keyboard") == 0 || strcasecmp(key, "debug-keyboard") == 0) {
            if (strcasecmp(clean_val, "true") == 0 || strcasecmp(clean_val, "1") == 0 ||
                strcasecmp(clean_val, "yes") == 0 || strcasecmp(clean_val, "on") == 0) {
                debug_keyboard = 1;
            }
        } else if (strcasecmp(key, "copy_keys") == 0 || strcasecmp(key, "copy_key") == 0 ||
                   strcasecmp(key, "copy-keys") == 0 || strcasecmp(key, "copy-key") == 0) {
            parse_key_list(clean_val, ACTION_COPY);
        } else if (strcasecmp(key, "paste_keys") == 0 || strcasecmp(key, "paste_key") == 0 ||
                   strcasecmp(key, "paste-keys") == 0 || strcasecmp(key, "paste-key") == 0) {
            parse_key_list(clean_val, ACTION_PASTE);
        }
    }
    fclose(f);
}

static void load_config(void) {
    char cfg_path[PATH_MAX] = {0};
    if (resolve_config_path(cfg_path, sizeof(cfg_path))) {
        load_config_from_file(cfg_path);
    }
}

static char active_theme_path[PATH_MAX] = {0};
static time_t active_theme_mtime = 0;
static ino_t active_theme_ino = 0;
static uint64_t last_theme_check_us = 0;

static int resolve_theme_path(char *out_path, size_t max_len) {
    if (!out_path || max_len == 0) return 0;
    out_path[0] = '\0';

    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];

    // 1. User explicit override: $XDG_CONFIG_HOME/goatty/colors or ~/.config/goatty/colors
    //    (falls back to ~/.config/dwmterm/colors for backward compatibility)
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/goatty/colors", xdg);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/dwmterm/colors", xdg);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/goatty/colors", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/.config/dwmterm/colors", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }

    // 2. Active desktop session theme: ~/.local/state/$DESKTOP_SESSION/current/theme/colors.toml or ghostty.conf
    const char *desktop_session = getenv("DESKTOP_SESSION");
    if (home && *home && desktop_session && *desktop_session) {
        snprintf(path, sizeof(path), "%s/.local/state/%s/current/theme/colors.toml", home, desktop_session);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/.local/state/%s/current/theme/ghostty.conf", home, desktop_session);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }

    // 3. DWM-Titus theme: $XDG_CONFIG_HOME/dwm/themes.toml or ~/.config/dwm-titus/themes.toml
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/dwm/themes.toml", xdg);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/dwm/themes.toml", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
        snprintf(path, sizeof(path), "%s/.config/dwm-titus/themes.toml", home);
        if (access(path, R_OK) == 0) {
            snprintf(out_path, max_len, "%s", path);
            return 1;
        }
    }

    return 0; // Built-in default
}

static void load_theme_colors_from_file(const char *custom_path, int initial) {
    uint32_t old_bg = color_bg;
    uint32_t old_fg = color_fg;

    // Reset to defaults first so missing keys in custom themes fallback cleanly
    memcpy(ansi_palette, default_ansi_palette, sizeof(ansi_palette));
    color_bg = DEFAULT_COLOR_BG;
    color_fg = DEFAULT_COLOR_FG;
    color_sel_bg = DEFAULT_COLOR_SEL_BG;
    color_sel_fg = DEFAULT_COLOR_SEL_FG;
    color_hud_bg = DEFAULT_COLOR_HUD_BG;
    color_hud_fg = DEFAULT_COLOR_HUD_FG;

    if (!custom_path || !*custom_path) {
        if (!initial) {
            int total_cells = live_term.cols * live_term.rows;
            for (int i = 0; i < total_cells; i++) {
                if (live_term.primary_grid && live_term.primary_grid[i].bg == old_bg) live_term.primary_grid[i].bg = color_bg;
                if (live_term.primary_grid && live_term.primary_grid[i].fg == old_fg) live_term.primary_grid[i].fg = color_fg;
                if (live_term.alt_grid && live_term.alt_grid[i].bg == old_bg) live_term.alt_grid[i].bg = color_bg;
                if (live_term.alt_grid && live_term.alt_grid[i].fg == old_fg) live_term.alt_grid[i].fg = color_fg;
                if (replay_term.primary_grid && replay_term.primary_grid[i].bg == old_bg) replay_term.primary_grid[i].bg = color_bg;
                if (replay_term.primary_grid && replay_term.primary_grid[i].fg == old_fg) replay_term.primary_grid[i].fg = color_fg;
                if (replay_term.alt_grid && replay_term.alt_grid[i].bg == old_bg) replay_term.alt_grid[i].bg = color_bg;
                if (replay_term.alt_grid && replay_term.alt_grid[i].fg == old_fg) replay_term.alt_grid[i].fg = color_fg;
            }
            if (live_term.cur_bg == old_bg) live_term.cur_bg = color_bg;
            if (live_term.cur_fg == old_fg) live_term.cur_fg = color_fg;
            if (replay_term.cur_bg == old_bg) replay_term.cur_bg = color_bg;
            if (replay_term.cur_fg == old_fg) replay_term.cur_fg = color_fg;
            if (win && dpy) {
                XSetWindowBackground(dpy, win, color_bg);
            }
            if (dirty) {
                memset(dirty, 1, live_term.rows * sizeof(uint8_t));
            }
            dirty_all = 1;
        }
        return;
    }

    FILE *f = fopen(custom_path, "r");
    if (!f) return;

    char active_theme_name[64] = {0};
    char target_section[128] = {0};
    char current_section[128] = {0};
    char line[512];

    // Pass 1: detect if this is a sectioned TOML file with [active] theme = "name"
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        if (*p == '[') {
            char *end_b = strchr(p, ']');
            if (end_b) {
                size_t slen = (size_t)(end_b - (p + 1));
                if (slen >= sizeof(current_section)) slen = sizeof(current_section) - 1;
                memcpy(current_section, p + 1, slen);
                current_section[slen] = '\0';
                char *cs_end = current_section + strlen(current_section) - 1;
                while (cs_end >= current_section && (*cs_end == ' ' || *cs_end == '\t')) { *cs_end = '\0'; cs_end--; }
            }
            continue;
        }
        if (strcasecmp(current_section, "active") == 0) {
            char *sep = strpbrk(p, "=:");
            if (sep) {
                char k[64] = {0}, v[64] = {0};
                size_t klen = (size_t)(sep - p);
                if (klen >= sizeof(k)) klen = sizeof(k) - 1;
                memcpy(k, p, klen);
                k[klen] = '\0';
                char *ke = k + strlen(k) - 1;
                while (ke >= k && (*ke == ' ' || *ke == '\t')) { *ke = '\0'; ke--; }

                char *val_p = sep + 1;
                while (*val_p == ' ' || *val_p == '\t' || *val_p == '"' || *val_p == '\'') val_p++;
                snprintf(v, sizeof(v), "%s", val_p);
                char *ve = v + strlen(v) - 1;
                while (ve >= v && (*ve == ' ' || *ve == '\t' || *ve == '"' || *ve == '\'' || *ve == '\n' || *ve == '\r')) { *ve = '\0'; ve--; }

                if (strcasecmp(k, "theme") == 0 && v[0]) {
                    snprintf(active_theme_name, sizeof(active_theme_name), "%s", v);
                    snprintf(target_section, sizeof(target_section), "theme.%s", active_theme_name);
                }
            }
        }
    }

    fseek(f, 0, SEEK_SET);
    current_section[0] = '\0';

    // Pass 2: parse key/value pairs
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\0') continue;

        if (*p == '[') {
            char *end_b = strchr(p, ']');
            if (end_b) {
                size_t slen = (size_t)(end_b - (p + 1));
                if (slen >= sizeof(current_section)) slen = sizeof(current_section) - 1;
                memcpy(current_section, p + 1, slen);
                current_section[slen] = '\0';
                char *cs_end = current_section + strlen(current_section) - 1;
                while (cs_end >= current_section && (*cs_end == ' ' || *cs_end == '\t')) { *cs_end = '\0'; cs_end--; }
            }
            continue;
        }

        // Section filter
        int in_valid_section = 0;
        if (target_section[0] != '\0') {
            in_valid_section = (strcasecmp(current_section, target_section) == 0);
        } else {
            in_valid_section = (current_section[0] == '\0' ||
                                strcasecmp(current_section, "theme") == 0 ||
                                strcasecmp(current_section, "colors") == 0);
        }
        if (!in_valid_section) continue;

        char key[64] = {0};
        char val[128] = {0};
        char *sep = strpbrk(p, "=:");
        if (sep) {
            size_t klen = (size_t)(sep - p);
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, p, klen);
            key[klen] = '\0';
            char *ke = key + strlen(key) - 1;
            while (ke >= key && (*ke == ' ' || *ke == '\t')) { *ke = '\0'; ke--; }

            char *v = sep + 1;
            while (*v == ' ' || *v == '\t') v++;
            snprintf(val, sizeof(val), "%s", v);
            char *ve = val + strlen(val) - 1;
            while (ve >= val && (*ve == ' ' || *ve == '\t' || *ve == '\n' || *ve == '\r')) { *ve = '\0'; ve--; }
        } else {
            if (sscanf(p, "%63s %127s", key, val) != 2) continue;
        }

        // Strip surrounding quotes
        char *clean_val = val;
        while (*clean_val == '"' || *clean_val == '\'') clean_val++;
        char *cve = clean_val + strlen(clean_val) - 1;
        while (cve >= clean_val && (*cve == '"' || *cve == '\'')) { *cve = '\0'; cve--; }

        if (strcasecmp(key, "background") == 0 || strcasecmp(key, "bg") == 0 || strcasecmp(key, "term_bg") == 0) {
            color_bg = parse_hex_color(clean_val, color_bg);
            ansi_palette[0] = color_bg;
        } else if (strcasecmp(key, "foreground") == 0 || strcasecmp(key, "fg") == 0 || strcasecmp(key, "term_fg") == 0) {
            color_fg = parse_hex_color(clean_val, color_fg);
            ansi_palette[7] = color_fg;
        } else if (strcasecmp(key, "selection") == 0 || strcasecmp(key, "selection_bg") == 0 ||
                   strcasecmp(key, "selection-background") == 0 || strcasecmp(key, "sel_bg") == 0) {
            color_sel_bg = parse_hex_color(clean_val, color_sel_bg);
        } else if (strcasecmp(key, "selection_fg") == 0 || strcasecmp(key, "selection-foreground") == 0 ||
                   strcasecmp(key, "sel_fg") == 0) {
            color_sel_fg = parse_hex_color(clean_val, color_sel_fg);
        } else if (strcasecmp(key, "black") == 0 || strcasecmp(key, "term_color0") == 0) {
            ansi_palette[0] = parse_hex_color(clean_val, ansi_palette[0]);
        } else if (strcasecmp(key, "red") == 0 || strcasecmp(key, "term_color1") == 0) {
            ansi_palette[1] = parse_hex_color(clean_val, ansi_palette[1]);
        } else if (strcasecmp(key, "green") == 0 || strcasecmp(key, "term_color2") == 0) {
            ansi_palette[2] = parse_hex_color(clean_val, ansi_palette[2]);
        } else if (strcasecmp(key, "yellow") == 0 || strcasecmp(key, "term_color3") == 0) {
            ansi_palette[3] = parse_hex_color(clean_val, ansi_palette[3]);
        } else if (strcasecmp(key, "blue") == 0 || strcasecmp(key, "term_color4") == 0) {
            ansi_palette[4] = parse_hex_color(clean_val, ansi_palette[4]);
        } else if (strcasecmp(key, "magenta") == 0 || strcasecmp(key, "purple") == 0 || strcasecmp(key, "term_color5") == 0) {
            ansi_palette[5] = parse_hex_color(clean_val, ansi_palette[5]);
        } else if (strcasecmp(key, "cyan") == 0 || strcasecmp(key, "term_color6") == 0) {
            ansi_palette[6] = parse_hex_color(clean_val, ansi_palette[6]);
        } else if (strcasecmp(key, "white") == 0 || strcasecmp(key, "term_color7") == 0) {
            ansi_palette[7] = parse_hex_color(clean_val, ansi_palette[7]);
        } else if (strcasecmp(key, "muted") == 0 || strcasecmp(key, "bright_black") == 0 ||
                   strcasecmp(key, "dark_foreground") == 0 || strcasecmp(key, "term_color8") == 0) {
            ansi_palette[8] = parse_hex_color(clean_val, ansi_palette[8]);
        } else if (strcasecmp(key, "bright_red") == 0 || strcasecmp(key, "term_color9") == 0) {
            ansi_palette[9] = parse_hex_color(clean_val, ansi_palette[9]);
        } else if (strcasecmp(key, "bright_green") == 0 || strcasecmp(key, "term_color10") == 0) {
            ansi_palette[10] = parse_hex_color(clean_val, ansi_palette[10]);
        } else if (strcasecmp(key, "bright_yellow") == 0 || strcasecmp(key, "term_color11") == 0) {
            ansi_palette[11] = parse_hex_color(clean_val, ansi_palette[11]);
        } else if (strcasecmp(key, "bright_blue") == 0 || strcasecmp(key, "term_color12") == 0) {
            ansi_palette[12] = parse_hex_color(clean_val, ansi_palette[12]);
        } else if (strcasecmp(key, "bright_magenta") == 0 || strcasecmp(key, "bright_purple") == 0 ||
                   strcasecmp(key, "term_color13") == 0) {
            ansi_palette[13] = parse_hex_color(clean_val, ansi_palette[13]);
        } else if (strcasecmp(key, "bright_cyan") == 0 || strcasecmp(key, "term_color14") == 0) {
            ansi_palette[14] = parse_hex_color(clean_val, ansi_palette[14]);
        } else if (strcasecmp(key, "bright_white") == 0 || strcasecmp(key, "bright_foreground") == 0 ||
                   strcasecmp(key, "light_foreground") == 0 || strcasecmp(key, "term_color15") == 0) {
            ansi_palette[15] = parse_hex_color(clean_val, ansi_palette[15]);
        } else if (strncasecmp(key, "color", 5) == 0 && (key[5] >= '0' && key[5] <= '9')) {
            int c_idx = atoi(key + 5);
            if (c_idx >= 0 && c_idx < 16) {
                ansi_palette[c_idx] = parse_hex_color(clean_val, ansi_palette[c_idx]);
            }
        } else if (strcasecmp(key, "palette") == 0) {
            int c_idx = atoi(clean_val);
            char *peq = strchr(clean_val, '=');
            if (peq && c_idx >= 0 && c_idx < 16) {
                ansi_palette[c_idx] = parse_hex_color(peq + 1, ansi_palette[c_idx]);
            }
        }
    }
    fclose(f);

    if (!initial) {
        if (color_bg != old_bg || color_fg != old_fg) {
            int total_cells = live_term.cols * live_term.rows;
            for (int i = 0; i < total_cells; i++) {
                if (live_term.primary_grid && live_term.primary_grid[i].bg == old_bg) live_term.primary_grid[i].bg = color_bg;
                if (live_term.primary_grid && live_term.primary_grid[i].fg == old_fg) live_term.primary_grid[i].fg = color_fg;
                if (live_term.alt_grid && live_term.alt_grid[i].bg == old_bg) live_term.alt_grid[i].bg = color_bg;
                if (live_term.alt_grid && live_term.alt_grid[i].fg == old_fg) live_term.alt_grid[i].fg = color_fg;

                if (replay_term.primary_grid && replay_term.primary_grid[i].bg == old_bg) replay_term.primary_grid[i].bg = color_bg;
                if (replay_term.primary_grid && replay_term.primary_grid[i].fg == old_fg) replay_term.primary_grid[i].fg = color_fg;
                if (replay_term.alt_grid && replay_term.alt_grid[i].bg == old_bg) replay_term.alt_grid[i].bg = color_bg;
                if (replay_term.alt_grid && replay_term.alt_grid[i].fg == old_fg) replay_term.alt_grid[i].fg = color_fg;
            }
            if (live_term.cur_bg == old_bg) live_term.cur_bg = color_bg;
            if (live_term.cur_fg == old_fg) live_term.cur_fg = color_fg;
            if (replay_term.cur_bg == old_bg) replay_term.cur_bg = color_bg;
            if (replay_term.cur_fg == old_fg) replay_term.cur_fg = color_fg;
        }
        if (win && dpy) {
            XSetWindowBackground(dpy, win, color_bg);
        }
        if (dirty) {
            memset(dirty, 1, live_term.rows * sizeof(uint8_t));
        }
        dirty_all = 1;
    }
}

static void load_theme_colors(int initial) {
    char theme_path[PATH_MAX] = {0};
    int found = resolve_theme_path(theme_path, sizeof(theme_path));
    if (found && theme_path[0]) {
        load_theme_colors_from_file(theme_path, initial);
        struct stat st;
        if (stat(theme_path, &st) == 0) {
            snprintf(active_theme_path, sizeof(active_theme_path), "%s", theme_path);
            active_theme_mtime = st.st_mtime;
            active_theme_ino = st.st_ino;
        }
    } else {
        load_theme_colors_from_file(NULL, initial);
        active_theme_path[0] = '\0';
        active_theme_mtime = 0;
        active_theme_ino = 0;
    }
}

static void check_and_reload_theme(void) {
    char cur_path[PATH_MAX] = {0};
    int found = resolve_theme_path(cur_path, sizeof(cur_path));

    if (strcmp(cur_path, active_theme_path) != 0) {
        load_theme_colors(0);
        return;
    }

    if (found && cur_path[0]) {
        struct stat st;
        if (stat(cur_path, &st) == 0) {
            if (st.st_mtime != active_theme_mtime || st.st_ino != active_theme_ino) {
                load_theme_colors(0);
            }
        }
    }
}

static void configure_child_env(void) {
    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    setenv("TERM_PROGRAM", "goatty", 0);
    setenv("TERM_PROGRAM_VERSION", VERSION, 0);
#ifdef DATADIR
    setenv("GOATTY_DATADIR", DATADIR, 0);
#endif
    if (shell_integration) {
        // Let fish autoload kitty's shell integration (OSC 133 prompt marks
        // power click-to-move-cursor). The integration script removes its own
        // XDG_DATA_DIRS entry and erases this variable once loaded.
        static const char *si_dir = "/usr/lib/kitty/shell-integration";
        if (access("/usr/lib/kitty/shell-integration/fish/vendor_conf.d", F_OK) == 0) {
            const char *xdg = getenv("XDG_DATA_DIRS");
            char newdirs[4096];
            if (xdg && *xdg) snprintf(newdirs, sizeof(newdirs), "%s:%s", si_dir, xdg);
            else snprintf(newdirs, sizeof(newdirs), "%s", si_dir);
            setenv("XDG_DATA_DIRS", newdirs, 1);
            setenv("KITTY_FISH_XDG_DATA_DIR", si_dir, 1);
            setenv("KITTY_SHELL_INTEGRATION", "enabled", 1);
        }
    }
}

// ============================================================================
// Kitty keyboard protocol encoder (port of kitty's key_encoding.c)
// ============================================================================

typedef struct {
    uint32_t key;           // kitty key number: codepoint or KFK_* functional code
    uint32_t shifted_key;   // shifted variant for alternate reporting (0 if none)
    uint32_t alternate_key; // alternate-layout variant (0 if none)
    unsigned int mods;      // KBD_MOD_* bitfield
    int action;             // KBD_ACT_*
    const char *text;       // UTF-8 text associated with the event (may be NULL)
    int has_text;
    uint32_t serial;        // serial to report (0 = do not report)
} KbdKeyEvent;

typedef struct {
    uint32_t key, shifted_key, alternate_key;
    int add_alternates, has_mods, add_actions, add_text;
    char encoded_mods[8];
    const char *text;
    int action;
    uint32_t serial;
} KbdEncodingData;

static int kbd_is_modifier_key(uint32_t key) {
    return (key >= KFK_LEFT_SHIFT && key <= KFK_ISO_LEVEL5_SHIFT) ||
           key == KFK_CAPS_LOCK || key == KFK_SCROLL_LOCK || key == KFK_NUM_LOCK;
}

static void kbd_init_encoding_data(KbdEncodingData *ans, const KbdKeyEvent *ev, unsigned int kflags) {
    const int report_events = (kflags & KBD_FLAG_EVENT_TYPES) != 0;
    const int report_alternates = (kflags & KBD_FLAG_ALTERNATES) != 0;
    const int embed_text = (kflags & KBD_FLAG_TEXT) != 0;

    ans->add_actions = report_events && ev->action != KBD_ACT_PRESS;
    ans->has_mods = ev->mods != 0;
    snprintf(ans->encoded_mods, sizeof(ans->encoded_mods), "%u", ev->mods + 1);
    ans->add_alternates = report_alternates &&
                          ((ev->shifted_key && (ev->mods & KBD_MOD_SHIFT)) || ev->alternate_key);
    if (ans->add_alternates) {
        if (ev->mods & KBD_MOD_SHIFT) ans->shifted_key = ev->shifted_key;
        ans->alternate_key = ev->alternate_key;
    }
    ans->action = ev->action;
    ans->key = ev->key;
    ans->add_text = embed_text && ev->has_text && ev->text && ev->text[0];
    ans->text = ev->text;
    ans->serial = ((kflags & KBD_FLAG_SERIALS) && ev->serial) ? ev->serial : 0;
}

// Appends to output at *pos, only if it fits whole before limit; returns 0 if not
static int kbd_append(char *output, int *pos, int limit, const char *fmt, ...) {
    if (*pos >= limit) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(output + *pos, (size_t)(limit - *pos + 1), fmt, ap);
    va_end(ap);
    if (n < 0 || *pos + n > limit) {
        output[*pos] = 0;
        return 0;
    }
    *pos += n;
    return 1;
}

static int kbd_serialize(const KbdEncodingData *data, char *output, int out_max, char csi_trailer) {
    int pos = 0;
    const int limit = out_max - 2;
    int second_field_not_empty = data->has_mods || data->add_actions;
    int third_field_not_empty = data->add_text;
    int add_report = data->serial != 0;
    char report[16] = {0};
    if (add_report) snprintf(report, sizeof(report), ";%u", data->serial);
    int text_limit = limit - (int)strlen(report) - (add_report ? 1 : 0);

    kbd_append(output, &pos, limit, "\x1b[");
    if (data->key != 1 || data->add_alternates || second_field_not_empty ||
        third_field_not_empty || add_report) {
        kbd_append(output, &pos, limit, "%u", data->key);
    }
    if (data->add_alternates) {
        kbd_append(output, &pos, limit, ":");
        if (data->shifted_key) kbd_append(output, &pos, limit, "%u", data->shifted_key);
        if (data->alternate_key) kbd_append(output, &pos, limit, ":%u", data->alternate_key);
    }
    if (second_field_not_empty || third_field_not_empty || add_report) {
        kbd_append(output, &pos, limit, ";");
        if (second_field_not_empty) kbd_append(output, &pos, limit, "%s", data->encoded_mods);
        else if (add_report) kbd_append(output, &pos, limit, "1");
        if (data->add_actions) kbd_append(output, &pos, limit, ":%u", data->action + 1);
    }
    int third_field_written = 0;
    if (third_field_not_empty) {
        const char *p = data->text;
        uint32_t codep;
        int fits = 1;
        while (*p && fits) {
            // decode one whole UTF-8 code point; invalid bytes are skipped
            const unsigned char *s = (const unsigned char *)p;
            int rem;
            if (s[0] < 0x80) { codep = s[0]; rem = 0; }
            else if ((s[0] & 0xE0) == 0xC0) { codep = s[0] & 0x1F; rem = 1; }
            else if ((s[0] & 0xF0) == 0xE0) { codep = s[0] & 0x0F; rem = 2; }
            else if ((s[0] & 0xF8) == 0xF0) { codep = s[0] & 0x07; rem = 3; }
            else { p++; continue; }
            int bad = 0;
            for (int i = 1; i <= rem; i++) {
                if ((s[i] & 0xC0) != 0x80) { bad = 1; break; }
                codep = (codep << 6) | (s[i] & 0x3F);
            }
            p += 1 + rem;
            if (bad) continue;
            fits = kbd_append(output, &pos, text_limit,
                              third_field_written ? ":%u" : ";%u", codep);
            third_field_written |= fits;
        }
    }
    if (add_report) {
        if (!third_field_written) kbd_append(output, &pos, limit, ";");
        kbd_append(output, &pos, limit, "%s", report);
    }
    output[pos++] = csi_trailer;
    output[pos] = 0;
    return pos;
}

static uint32_t kbd_convert_kp_key(uint32_t key_number) {
    switch (key_number) {
        case KFK_KP_ENTER: return KFK_ENTER;
        case KFK_KP_HOME: return KFK_HOME;
        case KFK_KP_END: return KFK_END;
        case KFK_KP_INSERT: return KFK_INSERT;
        case KFK_KP_DELETE: return KFK_DELETE;
        case KFK_KP_PAGE_UP: return KFK_PAGE_UP;
        case KFK_KP_PAGE_DOWN: return KFK_PAGE_DOWN;
        case KFK_KP_UP: return KFK_UP;
        case KFK_KP_DOWN: return KFK_DOWN;
        case KFK_KP_LEFT: return KFK_LEFT;
        case KFK_KP_RIGHT: return KFK_RIGHT;
        case KFK_KP_DECIMAL: return '.';
        case KFK_KP_DIVIDE: return '/';
        case KFK_KP_MULTIPLY: return '*';
        case KFK_KP_SUBTRACT: return '-';
        case KFK_KP_ADD: return '+';
        case KFK_KP_EQUAL: return '=';
        default: break;
    }
    if (key_number >= KFK_KP_0 && key_number <= KFK_KP_9) {
        return (uint32_t)('0' + (key_number - KFK_KP_0));
    }
    return key_number;
}

static int kbd_legacy_functional_with_mods(uint32_t key_number, const KbdKeyEvent *ev,
                                           char *output, int out_max) {
    const char *prefix = (ev->mods & KBD_MOD_ALT) ? "\x1b" : "";
    const char *main_bytes = "";
    switch (key_number) {
        case KFK_ENTER: main_bytes = "\x0d"; break;
        case KFK_ESCAPE: main_bytes = "\x1b"; break;
        case KFK_BACKSPACE: main_bytes = (ev->mods & KBD_MOD_CTRL) ? "\x08" : "\x7f"; break;
        case KFK_TAB:
            if (ev->mods & KBD_MOD_SHIFT) {
                prefix = (ev->mods & KBD_MOD_ALT) ? "\x1b\x1b" : "\x1b";
                main_bytes = "[Z";
            } else {
                main_bytes = "\t";
            }
            break;
        default: return -1;
    }
    return snprintf(output, (size_t)out_max, "%s%s", prefix, main_bytes);
}

static int kbd_encode_function_key(const KbdKeyEvent *ev, unsigned int kflags,
                                   int cursor_key_mode, char *output, int out_max) {
    const int disambiguate = (kflags & KBD_FLAG_DISAMBIGUATE) != 0;
    const int report_events = (kflags & KBD_FLAG_EVENT_TYPES) != 0;
    const int all_keys = (kflags & KBD_FLAG_ALL_KEYS) != 0;
    const int legacy_mode = !report_events && !disambiguate && !all_keys;

    char csi_trailer = 'u';
    uint32_t key_number = ev->key;

    if (cursor_key_mode && legacy_mode && !ev->mods) {
        switch (key_number) {
            case KFK_UP: return snprintf(output, (size_t)out_max, "\x1bOA");
            case KFK_DOWN: return snprintf(output, (size_t)out_max, "\x1bOB");
            case KFK_RIGHT: return snprintf(output, (size_t)out_max, "\x1bOC");
            case KFK_LEFT: return snprintf(output, (size_t)out_max, "\x1bOD");
            case KFK_KP_BEGIN: return snprintf(output, (size_t)out_max, "\x1bOE");
            case KFK_END: return snprintf(output, (size_t)out_max, "\x1bOF");
            case KFK_HOME: return snprintf(output, (size_t)out_max, "\x1bOH");
            default: break;
        }
    }

    if (!ev->mods) {
        if (!disambiguate && !all_keys && key_number == KFK_ESCAPE) {
            return snprintf(output, (size_t)out_max, "\x1b");
        }
        if (legacy_mode) {
            switch (key_number) {
                case KFK_F1: return snprintf(output, (size_t)out_max, "\x1bOP");
                case KFK_F2: return snprintf(output, (size_t)out_max, "\x1bOQ");
                case KFK_F3: return snprintf(output, (size_t)out_max, "\x1bOR");
                case KFK_F4: return snprintf(output, (size_t)out_max, "\x1bOS");
                default: break;
            }
        }
        if (!all_keys) {
            switch (key_number) {
                case KFK_ENTER:
                    if (ev->action == KBD_ACT_RELEASE) return 0;
                    return snprintf(output, (size_t)out_max, "\r");
                case KFK_BACKSPACE:
                    if (ev->action == KBD_ACT_RELEASE) return 0;
                    return snprintf(output, (size_t)out_max, "\x7f");
                case KFK_TAB:
                    if (ev->action == KBD_ACT_RELEASE) return 0;
                    return snprintf(output, (size_t)out_max, "\t");
                default: break;
            }
        }
    } else if (legacy_mode) {
        int num = kbd_legacy_functional_with_mods(key_number, ev, output, out_max);
        if (num > -1) return num;
    }

    if (!(ev->mods & ~KBD_LOCK_MASK) && !all_keys) {
        switch (key_number) {
            case KFK_ENTER:
                if (ev->action == KBD_ACT_RELEASE) return 0;
                return snprintf(output, (size_t)out_max, "\r");
            case KFK_BACKSPACE:
                if (ev->action == KBD_ACT_RELEASE) return 0;
                return snprintf(output, (size_t)out_max, "\x7f");
            case KFK_TAB:
                if (ev->action == KBD_ACT_RELEASE) return 0;
                return snprintf(output, (size_t)out_max, "\t");
            default: break;
        }
    }

    switch (key_number) {
        case KFK_ESCAPE: key_number = 27; csi_trailer = 'u'; break;
        case KFK_ENTER: key_number = 13; csi_trailer = 'u'; break;
        case KFK_TAB: key_number = 9; csi_trailer = 'u'; break;
        case KFK_BACKSPACE: key_number = 127; csi_trailer = 'u'; break;
        case KFK_INSERT: key_number = 2; csi_trailer = '~'; break;
        case KFK_DELETE: key_number = 3; csi_trailer = '~'; break;
        case KFK_LEFT: key_number = 1; csi_trailer = 'D'; break;
        case KFK_RIGHT: key_number = 1; csi_trailer = 'C'; break;
        case KFK_UP: key_number = 1; csi_trailer = 'A'; break;
        case KFK_DOWN: key_number = 1; csi_trailer = 'B'; break;
        case KFK_PAGE_UP: key_number = 5; csi_trailer = '~'; break;
        case KFK_PAGE_DOWN: key_number = 6; csi_trailer = '~'; break;
        case KFK_HOME: key_number = 1; csi_trailer = 'H'; break;
        case KFK_END: key_number = 1; csi_trailer = 'F'; break;
        case KFK_F1: key_number = 1; csi_trailer = 'P'; break;
        case KFK_F2: key_number = 1; csi_trailer = 'Q'; break;
        case KFK_F3: key_number = 13; csi_trailer = '~'; break;
        case KFK_F4: key_number = 1; csi_trailer = 'S'; break;
        case KFK_F5: key_number = 15; csi_trailer = '~'; break;
        case KFK_F6: key_number = 17; csi_trailer = '~'; break;
        case KFK_F7: key_number = 18; csi_trailer = '~'; break;
        case KFK_F8: key_number = 19; csi_trailer = '~'; break;
        case KFK_F9: key_number = 20; csi_trailer = '~'; break;
        case KFK_F10: key_number = 21; csi_trailer = '~'; break;
        case KFK_F11: key_number = 23; csi_trailer = '~'; break;
        case KFK_F12: key_number = 24; csi_trailer = '~'; break;
        case KFK_KP_BEGIN: key_number = 1; csi_trailer = 'E'; break;
        case KFK_MENU:
            // use the same encoding as xterm for this key in legacy mode (F16)
            if (legacy_mode) { key_number = 29; csi_trailer = '~'; }
            break;
        default: break;
    }

    KbdEncodingData ed;
    memset(&ed, 0, sizeof(ed));
    kbd_init_encoding_data(&ed, ev, kflags);
    ed.key = key_number;
    ed.add_alternates = 0;
    return kbd_serialize(&ed, output, out_max, csi_trailer);
}

// xterm ctrl-key mapping (same generated table as kitty)
static char kbd_ctrled_key(char key) {
    switch (key) {
        case ' ': return 0;
        case '/': return 31;
        case '0': return 48;
        case '1': return 49;
        case '2': return 0;
        case '3': return 27;
        case '4': return 28;
        case '5': return 29;
        case '6': return 30;
        case '7': return 31;
        case '8': return 127;
        case '9': return 57;
        case '?': return 127;
        case '@': return 0;
        case '[': return 27;
        case '\\': return 28;
        case ']': return 29;
        case '^': return 30;
        case '_': return 31;
        case '~': return 30;
        default:
            if (key >= 'a' && key <= 'z') return (char)(key - 'a' + 1);
            return key;
    }
}

static int kbd_encode_printable_ascii_legacy(const KbdKeyEvent *ev, unsigned int mods,
                                             char *output, int out_max) {
    if (!mods) return snprintf(output, (size_t)out_max, "%c", (char)ev->key);

    char key = (char)ev->key;
    if (mods & KBD_MOD_SHIFT) {
        uint32_t shifted = ev->shifted_key;
        if (shifted && shifted != ev->key &&
            (!(mods & KBD_MOD_CTRL) || ev->key < 'a' || ev->key > 'z')) {
            key = (char)shifted;
            mods &= (unsigned)~KBD_MOD_SHIFT;
        }
    }

    if (mods == KBD_MOD_SHIFT) return snprintf(output, (size_t)out_max, "%c", key);
    if (mods == KBD_MOD_ALT) return snprintf(output, (size_t)out_max, "\x1b%c", key);
    if (mods == KBD_MOD_CTRL) return snprintf(output, (size_t)out_max, "%c", kbd_ctrled_key(key));
    if (mods == (KBD_MOD_CTRL | KBD_MOD_ALT)) {
        return snprintf(output, (size_t)out_max, "\x1b%c", kbd_ctrled_key(key));
    }
    if (key == ' ') {
        if (mods == (KBD_MOD_CTRL | KBD_MOD_SHIFT)) {
            return snprintf(output, (size_t)out_max, "%c", kbd_ctrled_key(' '));
        }
        if (mods == (KBD_MOD_ALT | KBD_MOD_SHIFT)) {
            return snprintf(output, (size_t)out_max, "\x1b%c", key);
        }
    }
    return 0;
}

static int kbd_is_legacy_ascii_key(uint32_t key) {
    if (key >= 'a' && key <= 'z') return 1;
    if (key >= '0' && key <= '9') return 1;
    switch (key) {
        case '!': case '@': case '#': case '$': case '%': case '^': case '&':
        case '*': case '(': case ')': case '`': case '~': case '-': case '_':
        case '=': case '+': case '[': case '{': case ']': case '}': case '\\':
        case '|': case ';': case ':': case '\'': case '"': case ',': case '<':
        case '.': case '>': case '/': case '?': case ' ':
            return 1;
        default: return 0;
    }
}

// Encode a key event for the pty.
// Returns: >0 = bytes written to output; 0 = nothing to send;
//          -1 = send ev->text to the child as-is (text passthrough).
static int kbd_encode_key_event(const KbdKeyEvent *e, int cursor_key_mode,
                                unsigned int kflags, char *output, int out_max) {
    const int disambiguate = (kflags & KBD_FLAG_DISAMBIGUATE) != 0;
    const int report_events = (kflags & KBD_FLAG_EVENT_TYPES) != 0;
    const int all_keys = (kflags & KBD_FLAG_ALL_KEYS) != 0;

    // Modifier keys are only reported in all-keys mode
    if (!all_keys && kbd_is_modifier_key(e->key)) return 0;
    if (!e->key && !e->has_text) return 0;

    // Lock modifiers are reported only with enhancements that change the
    // encoding of keys, not with the pure additions
    unsigned int mods = e->mods;
    if (!(kflags & ~(KBD_FLAG_ALTERNATES | KBD_FLAG_SERIALS))) mods &= ~KBD_LOCK_MASK;

    KbdKeyEvent ev = *e;
    ev.mods = mods;

    if (!disambiguate && !all_keys && ev.key >= KFK_KP_0 && ev.key <= KFK_KP_BEGIN) {
        ev.key = kbd_convert_kp_key(ev.key);
    }

    if (!all_keys && ev.has_text && ev.text && ev.text[0] &&
        (ev.action == KBD_ACT_PRESS || ev.action == KBD_ACT_REPEAT)) {
        return -1;  // send text to child as-is
    }

    if (!report_events && ev.action == KBD_ACT_RELEASE) return 0;

    if (ev.key >= KFK_FIRST && ev.key <= KFK_LAST) {
        return kbd_encode_function_key(&ev, kflags, cursor_key_mode, output, out_max);
    }

    KbdEncodingData ed;
    memset(&ed, 0, sizeof(ed));
    kbd_init_encoding_data(&ed, &ev, kflags);
    int simple_encoding_ok = !ed.add_actions && !ed.add_alternates && !ed.add_text;

    if (simple_encoding_ok) {
        if (!ed.has_mods) {
            if (all_keys) return kbd_serialize(&ed, output, out_max, 'u');
            return codepoint_to_utf8(ev.key, output);
        }
        if (!disambiguate && !all_keys) {
            if (kbd_is_legacy_ascii_key(ev.key) ||
                (ev.shifted_key && kbd_is_legacy_ascii_key(ev.shifted_key))) {
                int ret = kbd_encode_printable_ascii_legacy(&ev, mods, output, out_max);
                if (ret > 0) return ret;
            }
            if ((mods == KBD_MOD_CTRL || mods == KBD_MOD_ALT ||
                 mods == (KBD_MOD_CTRL | KBD_MOD_ALT)) &&
                ev.alternate_key && !kbd_is_legacy_ascii_key(ev.key) &&
                kbd_is_legacy_ascii_key(ev.alternate_key)) {
                KbdKeyEvent alternate = ev;
                alternate.key = ev.alternate_key;
                alternate.alternate_key = 0;
                alternate.shifted_key = 0;
                int ret = kbd_encode_printable_ascii_legacy(&alternate, mods, output, out_max);
                if (ret > 0) return ret;
            }
        }
    }

    return kbd_serialize(&ed, output, out_max, 'u');
}

// ============================================================================
// X11 glue for the kitty keyboard protocol
// ============================================================================

// Pressed-key tracking to resolve press/repeat/release (GLFW semantics:
// a press while the same keycode is already down is a repeat; a release
// without a preceding press is ignored).
#define KBD_PRESSED_TRACK 16
static KeyCode pressed_keycodes[KBD_PRESSED_TRACK];
static int pressed_key_count = 0;

static int kbd_find_pressed(KeyCode kc) {
    for (int i = 0; i < pressed_key_count; i++) {
        if (pressed_keycodes[i] == kc) return i;
    }
    return -1;
}

static void kbd_mark_pressed(KeyCode kc, int down) {
    int idx = kbd_find_pressed(kc);
    if (down) {
        if (idx < 0 && pressed_key_count < KBD_PRESSED_TRACK) {
            pressed_keycodes[pressed_key_count++] = kc;
        }
    } else if (idx >= 0) {
        pressed_keycodes[idx] = pressed_keycodes[--pressed_key_count];
    }
}

// Serial numbers for the serials enhancement: random start, random increments
// of at most 65536, wrapping from INT32_MAX to 1 (splitmix64, like kitty).
static uint64_t kbd_serial_rng = 0;
static uint32_t kbd_serial_state = 0;

static uint64_t kbd_splitmix64(void) {
    uint64_t z = (kbd_serial_rng += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static uint32_t kbd_next_serial(void) {
    if (!kbd_serial_state) {
        kbd_serial_rng = (uint64_t)get_time_us() ^ ((uint64_t)getpid() << 32);
        kbd_serial_state = 1u + (uint32_t)(kbd_splitmix64() % 2147483647ULL);
    }
    uint16_t step = (uint16_t)kbd_splitmix64();
    const uint64_t next = (uint64_t)kbd_serial_state + 1u + step;
    kbd_serial_state = (uint32_t)(next > 2147483647ULL ? next - 2147483647ULL : next);
    return kbd_serial_state;
}

static uint32_t kbd_x11_keysym_to_functional(KeySym ks) {
    switch (ks) {
        case XK_Escape: return KFK_ESCAPE;
        case XK_Return: return KFK_ENTER;
        case XK_Tab: return KFK_TAB;
        case XK_ISO_Left_Tab: return KFK_TAB;
        case XK_BackSpace: return KFK_BACKSPACE;
        case XK_Insert: return KFK_INSERT;
        case XK_Delete: return KFK_DELETE;
        case XK_Left: return KFK_LEFT;
        case XK_Right: return KFK_RIGHT;
        case XK_Up: return KFK_UP;
        case XK_Down: return KFK_DOWN;
        case XK_Page_Up: return KFK_PAGE_UP;
        case XK_Page_Down: return KFK_PAGE_DOWN;
        case XK_Home: return KFK_HOME;
        case XK_End: return KFK_END;
        case XK_Caps_Lock: return KFK_CAPS_LOCK;
        case XK_Scroll_Lock: return KFK_SCROLL_LOCK;
        case XK_Num_Lock: return KFK_NUM_LOCK;
        case XK_Print: return KFK_PRINT_SCREEN;
        case XK_Pause: return KFK_PAUSE;
        case XK_Menu: return KFK_MENU;
        case XK_F1: return KFK_F1;
        case XK_F2: return KFK_F2;
        case XK_F3: return KFK_F3;
        case XK_F4: return KFK_F4;
        case XK_F5: return KFK_F5;
        case XK_F6: return KFK_F6;
        case XK_F7: return KFK_F7;
        case XK_F8: return KFK_F8;
        case XK_F9: return KFK_F9;
        case XK_F10: return KFK_F10;
        case XK_F11: return KFK_F11;
        case XK_F12: return KFK_F12;
        case XK_KP_0:
        case XK_KP_1:
        case XK_KP_2:
        case XK_KP_3:
        case XK_KP_4:
        case XK_KP_5:
        case XK_KP_6:
        case XK_KP_7:
        case XK_KP_8:
        case XK_KP_9:
            return KFK_KP_0 + (uint32_t)(ks - XK_KP_0);
        case XK_KP_Multiply: return KFK_KP_MULTIPLY;
        case XK_KP_Add: return KFK_KP_ADD;
        case XK_KP_Subtract: return KFK_KP_SUBTRACT;
        case XK_KP_Decimal: return KFK_KP_DECIMAL;
        case XK_KP_Divide: return KFK_KP_DIVIDE;
        case XK_KP_Enter: return KFK_KP_ENTER;
        case XK_KP_Equal: return KFK_KP_EQUAL;
        case XK_KP_Separator: return KFK_KP_SEPARATOR;
        case XK_KP_Left: return KFK_KP_LEFT;
        case XK_KP_Right: return KFK_KP_RIGHT;
        case XK_KP_Up: return KFK_KP_UP;
        case XK_KP_Down: return KFK_KP_DOWN;
        case XK_KP_Page_Up: return KFK_KP_PAGE_UP;
        case XK_KP_Page_Down: return KFK_KP_PAGE_DOWN;
        case XK_KP_Home: return KFK_KP_HOME;
        case XK_KP_End: return KFK_KP_END;
        case XK_KP_Insert: return KFK_KP_INSERT;
        case XK_KP_Delete: return KFK_KP_DELETE;
        case XK_KP_Begin:
        case XK_Begin: return KFK_KP_BEGIN;
        case XF86XK_AudioPlay: return KFK_MEDIA_PLAY;
        case XF86XK_AudioPause: return KFK_MEDIA_PAUSE;
        case XF86XK_AudioStop: return KFK_MEDIA_STOP;
        case XF86XK_AudioPrev: return KFK_MEDIA_TRACK_PREVIOUS;
        case XF86XK_AudioNext: return KFK_MEDIA_TRACK_NEXT;
        case XF86XK_AudioForward: return KFK_MEDIA_FAST_FORWARD;
        case XF86XK_AudioRewind: return KFK_MEDIA_REWIND;
        case XF86XK_AudioRecord: return KFK_MEDIA_RECORD;
        case XF86XK_AudioLowerVolume: return KFK_LOWER_VOLUME;
        case XF86XK_AudioRaiseVolume: return KFK_RAISE_VOLUME;
        case XF86XK_AudioMute: return KFK_MUTE_VOLUME;
        case XK_Shift_L: return KFK_LEFT_SHIFT;
        case XK_Control_L: return KFK_LEFT_CONTROL;
        case XK_Alt_L: return KFK_LEFT_ALT;
        case XK_Super_L: return KFK_LEFT_SUPER;
        case XK_Hyper_L: return KFK_LEFT_HYPER;
        case XK_Meta_L: return KFK_LEFT_META;
        case XK_Shift_R: return KFK_RIGHT_SHIFT;
        case XK_Control_R: return KFK_RIGHT_CONTROL;
        case XK_Alt_R: return KFK_RIGHT_ALT;
        case XK_Super_R: return KFK_RIGHT_SUPER;
        case XK_Hyper_R: return KFK_RIGHT_HYPER;
        case XK_Meta_R: return KFK_RIGHT_META;
        default: break;
    }
    if (ks >= XK_F13 && ks <= XK_F35) {
        return KFK_F13 + (uint32_t)(ks - XK_F13);
    }
    return 0;
}

// Map a text-producing keysym to its Unicode code point (0 if not text).
static uint32_t kbd_x11_keysym_to_codepoint(KeySym ks) {
    if (ks >= 0x20 && ks <= 0x7E) return (uint32_t)ks;      // ASCII
    if (ks >= 0xA0 && ks <= 0xFF) return (uint32_t)ks;      // Latin-1
    // X11 Unicode keysyms: 0x01000000 | codepoint
    if (ks >= 0x01000000 && ks <= 0x0110FFFF) {
        uint32_t cp = (uint32_t)(ks - 0x01000000);
        return cp <= 0x10FFFF ? cp : 0;
    }
    // Legacy keysyms in the low range map directly to Unicode
    if (ks >= 0x100 && ks <= 0x10FFFF) return (uint32_t)ks;
    return 0;
}

// Not perfect, but catches obvious symbol-only fonts: a terminal face must
// have basic Latin glyphs or it is unsafe as the primary font.
static int face_has_basic_latin(FT_Face f) {
    if (!f) return 0;
    if (FT_Get_Char_Index(f, 'A') == 0) return 0;
    if (FT_Get_Char_Index(f, 'h') == 0) return 0;
    if (FT_Get_Char_Index(f, '0') == 0) return 0;
    if (FT_Get_Char_Index(f, '>') == 0) return 0;
    return 1;
}

static int kbd_x11_group(void) {
    if (!dpy) return 0;
    XkbStateRec st;
    if (XkbGetState(dpy, XkbUseCoreKbd, &st) == Success) {
        // st.group is the effective group (accounts for latches)
        return st.group;
    }
    return 0;
}

// If the X event itself says this is plain ASCII, trust it over a possibly
// stale XKB group lookup (fixes 'h' becoming another layout's symbol under
// XWayland). Otherwise prefer the XKB-resolved base keysym.
static KeySym kbd_choose_effective_keysym(KeySym base_ks, KeySym cur_ks) {
    if (cur_ks == NoSymbol) return base_ks;
    if (base_ks == NoSymbol) return cur_ks;
    uint32_t base_cp = kbd_x11_keysym_to_codepoint(base_ks);
    uint32_t cur_cp = kbd_x11_keysym_to_codepoint(cur_ks);
    if (cur_cp >= 0x20 && cur_cp < 0x7f && base_cp != cur_cp) return cur_ks;
    if (base_cp == 0 && cur_cp != 0) return cur_ks;
    return base_ks;
}

// Shared key-encode-and-send core used by both the X11 and Wayland backends.
// base_ks/shifted_ks are resolved keysyms, mods is the KBD_MOD_* bitfield,
// numlock_on/text_blocked reflect the live modifier state.
static void kbd_send_to_pty_core(KeySym base_ks, KeySym shifted_ks, KeySym cur_ks,
                                 unsigned int mods, int numlock_on, int text_blocked,
                                 const char *kbuf, int klen, int action) {
    if (pty_master < 0) return;
    const unsigned int kflags = kbd_current_flags(&live_term);

    if (base_ks == NoSymbol) base_ks = cur_ks;

    // With NumLock on, keypad digits are reported as normal digits (GLFW behavior)
    KeySym eff_base = base_ks;
    if (numlock_on && eff_base >= XK_KP_0 && eff_base <= XK_KP_9) {
        eff_base = (KeySym)('0' + (eff_base - XK_KP_0));
    }

    KbdKeyEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.action = action;
    ev.mods = mods;

    eff_base = kbd_choose_effective_keysym(eff_base, cur_ks);

    // Key identity: functional key code or text code point
    uint32_t kfk = kbd_x11_keysym_to_functional(eff_base);
    if (!kfk) kfk = kbd_x11_keysym_to_functional(cur_ks);
    if (kfk) {
        ev.key = kfk;
    } else {
        uint32_t cp = kbd_x11_keysym_to_codepoint(eff_base);
        if (!cp && cur_ks != NoSymbol) cp = kbd_x11_keysym_to_codepoint(cur_ks);
        ev.key = cp;  // may be 0: a pure text event
    }

    // Modifier keys report their own state including the event's effect
    switch (ev.key) {
        case KFK_LEFT_SHIFT: case KFK_RIGHT_SHIFT:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_SHIFT)
                                                  : (mods | KBD_MOD_SHIFT);
            break;
        case KFK_LEFT_CONTROL: case KFK_RIGHT_CONTROL:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_CTRL)
                                                  : (mods | KBD_MOD_CTRL);
            break;
        case KFK_LEFT_ALT: case KFK_RIGHT_ALT:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_ALT)
                                                  : (mods | KBD_MOD_ALT);
            break;
        case KFK_LEFT_SUPER: case KFK_RIGHT_SUPER:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_SUPER)
                                                  : (mods | KBD_MOD_SUPER);
            break;
        case KFK_LEFT_HYPER: case KFK_RIGHT_HYPER:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_HYPER)
                                                  : (mods | KBD_MOD_HYPER);
            break;
        case KFK_LEFT_META: case KFK_RIGHT_META:
            ev.mods = (action == KBD_ACT_RELEASE) ? (mods & ~KBD_MOD_META)
                                                  : (mods | KBD_MOD_META);
            break;
        case KFK_CAPS_LOCK:
            ev.mods = (action == KBD_ACT_RELEASE) ? mods : (mods ^ KBD_MOD_CAPS);
            break;
        case KFK_NUM_LOCK:
            ev.mods = (action == KBD_ACT_RELEASE) ? mods : (mods ^ KBD_MOD_NUMLOCK);
            break;
        default: break;
    }

    // Associated text: only when text-producing modifiers are not held, and
    // never for ASCII control characters (kitty rules)
    ev.text = NULL;
    ev.has_text = 0;
    if (!text_blocked && klen > 0) {
        unsigned char c0 = (unsigned char)kbuf[0];
        if (!((c0 >= 1 && c0 <= 31) || c0 == 127)) {
            ev.has_text = 1;
            ev.text = kbuf;
        }
    }

    // Shifted key for the alternates enhancement
    if (kflags & KBD_FLAG_ALTERNATES) {
        uint32_t sh = kbd_x11_keysym_to_codepoint(shifted_ks);
        if (sh && sh != ev.key) ev.shifted_key = sh;
    }

    if (kflags & KBD_FLAG_SERIALS) ev.serial = kbd_next_serial();

    char out[KBD_KEY_BUFFER_SIZE];
    int n = kbd_encode_key_event(&ev, app_cursor_keys, kflags, out, (int)sizeof(out));
    if (n == -1) {
        if (debug_keyboard && ev.text) {
            fprintf(stderr, "goatty: text passthrough: ");
            for (const char *p = ev.text; *p; p++) {
                unsigned char c = (unsigned char)*p;
                if (isprint(c)) fprintf(stderr, "%c", c);
                else fprintf(stderr, "\\x%02x", c);
            }
            fprintf(stderr, " (mods %u action %d)\n", mods, action);
        }
        pty_write(pty_master, ev.text, strlen(ev.text));
    } else if (n > 0) {
        if (debug_keyboard) {
            fprintf(stderr, "goatty: key ");
            for (int i = 0; i < n; i++) {
                unsigned char c = (unsigned char)out[i];
                if (c == 27) fputs("^[ ", stderr);
                else if (isprint(c)) fprintf(stderr, "%c ", c);
                else fprintf(stderr, "0x%02x ", c);
            }
            fprintf(stderr, "(mods %u action %d)\n", mods, action);
        }
        pty_write(pty_master, out, (size_t)n);
    }
}

// X11 frontend: pull keysyms + modifiers out of the XKeyEvent and hand them
// to the shared encoder core.
static void kbd_x11_send_to_pty(const XKeyEvent *xev, KeySym cur_ks,
                                const char *kbuf, int klen, int action) {
    if (pty_master < 0) return;
    const unsigned int raw = (unsigned int)xev->state;

    unsigned int mods = 0;
    if (raw & ShiftMask) mods |= KBD_MOD_SHIFT;
    if (alt_mod_mask && (raw & alt_mod_mask)) mods |= KBD_MOD_ALT;
    if (raw & ControlMask) mods |= KBD_MOD_CTRL;
    if (super_mod_mask && (raw & super_mod_mask)) mods |= KBD_MOD_SUPER;
    if (hyper_mod_mask && (raw & hyper_mod_mask)) mods |= KBD_MOD_HYPER;
    if (meta_mod_mask && (raw & meta_mod_mask)) mods |= KBD_MOD_META;
    if (raw & LockMask) mods |= KBD_MOD_CAPS;
    if (raw & Mod2Mask) mods |= KBD_MOD_NUMLOCK;

    KeySym base_ks = NoSymbol, shifted_ks = NoSymbol;
    if (dpy) {
        int group = kbd_x11_group();
        base_ks = XkbKeycodeToKeysym(dpy, xev->keycode, group, 0);
        shifted_ks = XkbKeycodeToKeysym(dpy, xev->keycode, group, 1);
    }

    int numlock_on = (raw & Mod2Mask) != 0;
    int text_blocked = (raw & (ControlMask | alt_mod_mask | super_mod_mask |
                               hyper_mod_mask | meta_mod_mask)) != 0;

    kbd_send_to_pty_core(base_ks, shifted_ks, cur_ks, mods, numlock_on, text_blocked,
                         kbuf, klen, action);
}

static void handle_key_common(const XKeyEvent *xev, KeySym ksym, unsigned int state,
                              const char *kbuf, int len, int action);

static void handle_key_press_event(const XKeyEvent *xev, int action) {
    char kbuf[64];
    KeySym ksym = NoSymbol;
    int len = XLookupString((XKeyEvent *)xev, kbuf, sizeof(kbuf), &ksym, NULL);
    if (len < 0) len = 0;
    kbuf[sizeof(kbuf) - 1] = '\0';
    handle_key_common(xev, ksym, xev->state, kbuf, len, action);
}

// Terminal-level key handling shared by the X11 and Wayland backends.
// sym_mods is a BIND_MOD_* mask, ksym the keysym to match against. Returns 1
// if the key was consumed (must not be forwarded to the pty). Side effects
// that apply to any keypress (scrollback reset, selection clear) happen even
// when 0 is returned.
static int handle_common_key(KeySym ksym, unsigned int sym_mods, int action) {
    (void)action;
    if (cursor_blink_enabled) {
        cursor_blink_state = 1;
        last_cursor_blink_us = get_time_us();
    }

    if (hud_message[0] != '\0') {
        hud_message[0] = '\0';
        dirty_all = 1;
        return 1;
    }

    // Toggle Replay Mode with F1 or Ctrl+Shift+R
    if (ksym == XK_F1 || ((sym_mods & (BIND_MOD_CTRL | BIND_MOD_SHIFT)) == (BIND_MOD_CTRL | BIND_MOD_SHIFT) &&
                          (ksym == XK_R || ksym == XK_r))) {
        replay_mode = !replay_mode;
        if (replay_mode) {
            scroll_offset = 0;
            scrub_to_chunk(flight_count - 1);
        } else {
            dirty_all = 1;
        }
        return 1;
    }

    if (replay_mode) {
        // Replay Scrubber Navigation
        if (ksym == XK_Escape || ksym == XK_q) {
            replay_mode = 0;
            dirty_all = 1;
        } else if (ksym == XK_Left || ksym == XK_h) {
            scrub_to_chunk(replay_chunk_idx - ((sym_mods & BIND_MOD_SHIFT) ? 10 : 1));
        } else if (ksym == XK_Right || ksym == XK_l) {
            scrub_to_chunk(replay_chunk_idx + ((sym_mods & BIND_MOD_SHIFT) ? 10 : 1));
        } else if (ksym == XK_Home || ksym == XK_0) {
            scrub_to_chunk(0);
        } else if (ksym == XK_End || ksym == XK_dollar) {
            scrub_to_chunk(flight_count - 1);
        } else if (ksym == XK_e) {
            export_asciinema();
        }
        return 1;
    }

    // Font Zooming via Ctrl+Plus / Ctrl+Minus / Ctrl+0
    if (sym_mods & BIND_MOD_CTRL) {
        if (ksym == XK_equal || ksym == XK_plus || ksym == XK_KP_Add) {
            set_font_size(font_pt + 2);
            return 1;
        } else if (ksym == XK_minus || ksym == XK_underscore || ksym == XK_KP_Subtract) {
            set_font_size(font_pt - 2);
            return 1;
        } else if (ksym == XK_0 || ksym == XK_KP_0) {
            set_font_size(default_font_pt);
            return 1;
        }
    }

    // Configurable keybindings: Copy, Paste, etc.
    int act = match_keybinding_mods(sym_mods, ksym);
    if (act == ACTION_COPY) {
        // copy_selection_text() covers the X11 selections and, under
        // Wayland, the wl_data_device clipboard + primary selection.
        copy_selection_text();
        return 1;
    } else if (act == ACTION_PASTE) {
#ifdef USE_WAYLAND
        if (use_wayland) {
            wayland_paste_clipboard();
            return 1;
        }
#endif
        if (dpy && win) {
            clipboard_fetch_mode = CLIPBOARD_FETCH_PASTE;
            XConvertSelection(dpy, atom_clipboard, atom_utf8, atom_sel_data, win, CurrentTime);
        }
        return 1;
    }

    // Scrollback navigation via Shift+PageUp / Shift+PageDown
    if (sym_mods & BIND_MOD_SHIFT) {
        if (ksym == XK_Page_Up && !live_term.is_alt_screen) {
            scroll_offset += rows / 2;
            if (scroll_offset > hist_count) scroll_offset = hist_count;
            dirty_all = 1;
            return 1;
        } else if (ksym == XK_Page_Down && !live_term.is_alt_screen) {
            scroll_offset -= rows / 2;
            if (scroll_offset < 0) scroll_offset = 0;
            dirty_all = 1;
            return 1;
        }
    }

    if (scroll_offset > 0) {
        scroll_offset = 0;
        dirty_all = 1;
    }

    // Clear selection on typing
    if (sel_active || sel_start_r >= 0) {
        sel_active = 0;
        sel_start_r = sel_start_c = sel_end_r = sel_end_c = -1;
        dirty_all = 1;
    }

    return 0;
}

static void handle_key_common(const XKeyEvent *xev, KeySym ksym, unsigned int state,
                              const char *kbuf, int len, int action) {
    if (is_modifier_keysym(ksym)) {
        // Modifier keys only reach the pty in all-keys reporting mode
        if (kbd_current_flags(&live_term) & KBD_FLAG_ALL_KEYS) {
            kbd_x11_send_to_pty(xev, ksym, kbuf, len, action);
        }
        return;
    }

    if (handle_common_key(ksym, state_to_sym_mods(CLEAN_MASK(state)), action)) return;

    // DECARM: discard auto-repeat events when auto-repeat mode is off
    if (action == KBD_ACT_REPEAT && !decarm_mode) return;

    kbd_x11_send_to_pty(xev, ksym, kbuf, len, action);
}

static void handle_key_release_event(const XKeyEvent *xev) {
    if (replay_mode || hud_message[0] != '\0') return;
    const unsigned int kflags = kbd_current_flags(&live_term);
    if (!(kflags & KBD_FLAG_EVENT_TYPES)) return;

    char kbuf[64];
    KeySym ksym = NoSymbol;
    int len = XLookupString((XKeyEvent *)xev, kbuf, sizeof(kbuf), &ksym, NULL);
    if (len < 0) len = 0;
    kbuf[sizeof(kbuf) - 1] = '\0';

    if (is_modifier_keysym(ksym)) {
        if (kflags & KBD_FLAG_ALL_KEYS) {
            kbd_x11_send_to_pty(xev, ksym, kbuf, len, KBD_ACT_RELEASE);
        }
        return;
    }
    kbd_x11_send_to_pty(xev, ksym, kbuf, len, KBD_ACT_RELEASE);
}


#ifdef USE_WAYLAND
static void wayland_free_clipboard(void);
#endif

static void cleanup_resources(pid_t child_pid) {
    destroy_framebuffer();
#ifdef USE_WAYLAND
    wayland_free_clipboard();
#endif
    if (dpy) {
        if (gc) { XFreeGC(dpy, gc); gc = None; }
        if (win) { XDestroyWindow(dpy, win); win = None; }
        XCloseDisplay(dpy);
        dpy = NULL;
    }
    if (pty_master >= 0) {
        close(pty_master);
        pty_master = -1;
    }
    if (child_pid > 0) {
        kill(child_pid, SIGTERM);
        waitpid(child_pid, NULL, 0);
    }

    for (int i = 0; i < hist_max; i++) {
        if (history[i]) { free(history[i]); history[i] = NULL; }
    }
    for (int i = 0; i < MAX_FLIGHT_CHUNKS; i++) {
        if (flight_log[i].data) { free(flight_log[i].data); flight_log[i].data = NULL; }
    }
    free(live_term.primary_grid); live_term.primary_grid = NULL;
    free(live_term.alt_grid); live_term.alt_grid = NULL;
    free(replay_term.primary_grid); replay_term.primary_grid = NULL;
    free(replay_term.alt_grid); replay_term.alt_grid = NULL;
    free(dirty); dirty = NULL; dirty_cap = 0;
    free(rendered_rows); rendered_rows = NULL; rendered_rows_cap = 0;
    free(sel_text); sel_text = NULL;
    free(live_term.osc_buf); live_term.osc_buf = NULL;
    free(replay_term.osc_buf); replay_term.osc_buf = NULL;
    clear_glyph_cache();
    clear_shaped_cache();
    if (hb_font) { hb_font_destroy(hb_font); hb_font = NULL; }
    for (int i = 0; i < num_fallback_faces; i++) {
        if (fallback_faces[i]) {
            FT_Done_Face(fallback_faces[i]);
            fallback_faces[i] = NULL;
        }
    }
    num_fallback_faces = 0;
    if (ft_face_bold) { FT_Done_Face(ft_face_bold); ft_face_bold = NULL; }
    if (ft_face) { FT_Done_Face(ft_face); ft_face = NULL; }
    if (ft_lib) { FT_Done_FreeType(ft_lib); ft_lib = NULL; }
    if (fc_inited) { FcFini(); fc_inited = 0; }
}

// --- Click-to-move-cursor at shell prompt (kitty's mousemap 'prompt' action) ---

// Port of kitty's screen_cursor_at_a_shell_prompt: scan upward from the
// cursor; an OUTPUT_START above the cursor means we are in command output,
// a PROMPT_START means the cursor sits at an interactive prompt.
static int cursor_at_a_shell_prompt(void) {
    if (live_term.is_alt_screen || !live_term.cursor_visible || !live_term.prompt_kind) return -1;
    for (int y = live_term.cursor_y + 1; y-- > 0;) {
        switch (live_term.prompt_kind[y]) {
            case PK_OUTPUT_START: return -1;
            case PK_PROMPT_START:
            case PK_SECONDARY_PROMPT: return y;
            break;
            default: break;
        }
    }
    return -1;
}

// Count the arrow-key presses needed to move the shell's cursor from the
// click position to the terminal cursor (kitty's
// screen_fake_move_cursor_to_position counting rules). Returns the count;
// *key_right is set to 1 for RIGHT, 0 for LEFT.
static int count_arrow_presses(int click_x, int click_y, int *key_right) {
    int a_x = click_x, a_y = click_y;
    int b_x = live_term.cursor_x, b_y = live_term.cursor_y;
    int from_x, from_y, to_x, to_y;
    // Click before the cursor: back up with LEFT presses (wrapping across
    // lines like the shell's line editor does); after: forward with RIGHT.
    if (a_y < b_y || (a_y == b_y && a_x < b_x)) {
        from_x = a_x; from_y = a_y; to_x = b_x; to_y = b_y;
        *key_right = 0;
    } else {
        from_x = b_x; from_y = b_y; to_x = a_x; to_y = a_y;
        *key_right = 1;
    }
    int count = 0;
    for (int y = from_y, x = from_x; y <= to_y && y < live_term.rows; y++) {
        int x_limit = (y == to_y) ? to_x : live_term.cols;
        if (x_limit > live_term.cols) x_limit = live_term.cols;
        int found_non_empty = 0;
        while (x < x_limit) {
            Cell c = get_cell(y, x);
            if (c.codepoint == 0) {
                // Leading empty cells are skipped; once text has been found,
                // the first empty cell ends the line's count (zsh right-prompt
                // gap, fish multiline leading empties)
                if (!found_non_empty) { x++; continue; }
                count += 1;
                break;
            }
            found_non_empty = 1;
            x += (c.flags & FLAG_WIDE) ? 2 : 1;
            count += 1;  // one arrow press even across a double-width char
        }
        if (!found_non_empty) count += 1;  // blank line
        x = 0;
    }
    // Safety valve: a huge count means a click into blank space or stale
    // prompt marks — do not flood the child
    if (count > 4096) return 0;
    return count;
}

static void fake_move_cursor_to_position(int click_x, int click_y) {
    int key_right = 0;
    int count = count_arrow_presses(click_x, click_y, &key_right);
    if (count <= 0 || pty_master < 0) return;
    if (prompt_special_keys) {
        // The shell integration binds these exactly (fish: forward-char /
        // backward-char without autocompletion side effects)
        const char *seq = key_right ? "\x1b[1u" : "\x1b[1;1u";
        size_t len = key_right ? 4 : 6;
        for (int i = 0; i < count; i++) pty_write(pty_master, seq, len);
    } else {
        // Encode LEFT/RIGHT through the keyboard protocol so apps that
        // opted into CSI-u get the right bytes
        KbdKeyEvent ev = {0};
        ev.key = key_right ? KFK_RIGHT : KFK_LEFT;
        ev.action = KBD_ACT_PRESS;
        char out[64];
        int n = kbd_encode_key_event(&ev, 0, kbd_current_flags(&live_term), out, (int)sizeof(out));
        for (int i = 0; i < count && n > 0; i++) pty_write(pty_master, out, (size_t)n);
    }
}

// The full kitty mousemap 'prompt' action: only at a shell prompt, and never
// right after focusing the window (click-to-focus-then-type interference,
// kitty issue #4128).
static void move_cursor_to_click(int c, int r) {
    uint64_t now = get_time_us();
    if (last_focus_us && now - last_focus_us < 750000ULL) return;
    int prompt_y = cursor_at_a_shell_prompt();
    if (prompt_y < 0) return;
    // Only clicks within the prompt area may synthesize cursor movement
    if (r < prompt_y || r > live_term.cursor_y) return;
    if (prompt_supports_click_events) {
        // Synthetic SGR mouse press at the click position; the shell
        // integration handles it directly
        int cy = prompt_relative_click ? (r - prompt_y) : r;
        char mbuf[64];
        int mlen = snprintf(mbuf, sizeof(mbuf), "\x1b[<0;%d;%dM", c + 1, cy + 1);
        if (mlen > 0) pty_write(pty_master, mbuf, (size_t)mlen);
        return;
    }
    fake_move_cursor_to_position(c, r);
}

#ifdef USE_WAYLAND
// ===================== Native Wayland backend =====================
// Reuses the terminal core, render_frame (pixels[]), and the shared keyboard
// encoder (kbd_send_to_pty_core). Selected at runtime when WAYLAND_DISPLAY is
// set; the X11 path is untouched otherwise.
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-names.h>
#include "xdg-shell.h"
#ifdef HAVE_PRIMARY_SELECTION
#include "primary-selection-unstable-v1.h"
#endif
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/memfd.h>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif

static struct wl_display    *wl_dpy        = NULL;
static struct wl_registry   *wl_registry   = NULL;
static struct wl_compositor *wl_compositor = NULL;
static struct wl_shm        *wl_shm        = NULL;
static struct xdg_wm_base   *xdg_wm_base   = NULL;
static struct wl_surface    *wl_surf       = NULL;
static struct xdg_surface   *xdg_surf      = NULL;
static struct xdg_toplevel  *xdg_top       = NULL;
static struct wl_seat       *wl_seat       = NULL;
static struct wl_keyboard   *wl_kb         = NULL;
static struct wl_pointer    *wl_ptr        = NULL;

// Wayland clipboard support
static struct wl_data_device_manager *wl_data_device_mgr = NULL;
static struct wl_data_device         *wl_data_dev        = NULL;
static struct wl_data_source         *wl_clip_src        = NULL;
static struct wl_data_offer          *wl_clip_offer      = NULL;
static char                          *wl_clip_text       = NULL;
static size_t                         wl_clip_text_len   = 0;
static uint32_t                       wl_last_serial     = 0;  // last pointer/key serial, for set_selection
static int                            wl_offer_has_text  = 0;  // current clipboard offer provides text/plain

// Clipboard paste receive state (one paste in flight at a time)
static int   wl_paste_fd       = -1;  // read end of the receive pipe, >= 0 while pasting
static int   wl_paste_done     = 0;   // EOF reached; finish once the remainder is flushed
static int   wl_paste_bracket  = 0;   // \x1b[200~ sent; \x1b[201~ must close the paste
static char *wl_paste_buf      = NULL;  // bytes read but not yet written to the pty
static size_t wl_paste_buf_len = 0;
static size_t wl_paste_buf_cap = 0;

#ifdef HAVE_PRIMARY_SELECTION
// zwp_primary_selection: middle-click PRIMARY selection on Wayland
static struct zwp_primary_selection_device_manager_v1 *wl_prim_mgr = NULL;
static struct zwp_primary_selection_device_v1         *wl_prim_dev = NULL;
static struct zwp_primary_selection_offer_v1          *wl_prim_offer = NULL;
static struct zwp_primary_selection_source_v1         *wl_prim_src = NULL;
static char                                          *wl_prim_text = NULL;
static size_t                                         wl_prim_text_len = 0;
static int                                            wl_prim_has_text = 0;
#endif

static int wl_have_size = 0;
static int wl_running = 1;
static int wl_seat_caps = 0;
static int debug_wl = 0;          // GOATTY_DEBUG_WAYLAND

// shm presentation buffers (triple-buffered via per-slot release tracking)
#define WL_NUM_BUFFERS 3
typedef struct {
    int fd;
    struct wl_shm_pool *pool;
    struct wl_buffer *buf;
    uint32_t *map;
    int released;
} WlBufSlot;
static WlBufSlot wl_slots[WL_NUM_BUFFERS];
static int wl_buf_w = 0, wl_buf_h = 0, wl_buf_stride = 0;
// vsync pacing via wl_surface_frame: at most one commit may be in flight
static struct wl_callback *wl_frame_cb = NULL;
static int wl_frame_pending = 0;
static uint64_t wl_frame_req_us = 0;
static int wl_last_present_slot = -1;

// xkbcommon keyboard state
static struct xkb_context *xkb_ctx = NULL;
static struct xkb_keymap  *xkb_map = NULL;
static struct xkb_state   *xkb_state = NULL;
static unsigned char wl_key_down[256];
static int32_t wl_key_repeat_rate = 0;   // repeats per second (from compositor)
static int32_t wl_key_repeat_delay = 250; // ms before repeats start
static uint32_t wl_repeat_key = 0;       // key being repeated (0 = none)
static uint64_t wl_repeat_next_us = 0;   // next repeat timestamp

// pointer state
static double wl_ptr_fx = 0, wl_ptr_fy = 0;
static int wl_btn_mask = 0;   // bit0=left bit1=mid bit2=right
// scroll-wheel state: source/discrete classify axis events (GLFW model);
// wl_scroll_pending accumulates sub-cell touchpad scroll distance in pixels.
static int wl_axis_source = 0, wl_axis_discrete = 0;
static double wl_scroll_pending = 0;

static int wl_memfd(const char *name) {
#ifdef __NR_memfd_create
    return (int)syscall(__NR_memfd_create, name, MFD_CLOEXEC);
#else
    (void)name;
    return -1;
#endif
}

// ---- forward declarations of Wayland callbacks ----
static void wl_registry_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version);
static void wl_registry_global_remove(void *data, struct wl_registry *reg, uint32_t name);
static void xdg_wm_base_ping(void *data, struct xdg_wm_base *base, uint32_t serial);
static void xdg_surface_configure(void *data, struct xdg_surface *surf, uint32_t serial);
static void xdg_toplevel_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states);
static void xdg_toplevel_close(void *data, struct xdg_toplevel *top);
static void wl_seat_capability(void *data, struct wl_seat *seat, uint32_t caps);
static void wl_kb_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int32_t fd, uint32_t size);
static void wl_kb_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time, uint32_t key, uint32_t state);
static void wl_kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t group);
static void wl_kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surf, struct wl_array *keys);
static void wl_kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surf);
static void wl_ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy);
static void wl_ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf);
static void wl_ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time, wl_fixed_t sx, wl_fixed_t sy);
static void wl_ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial, uint32_t time, uint32_t button, uint32_t state);
static void wl_ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis, wl_fixed_t value);
static void wl_buf_release(void *data, struct wl_buffer *buf);
static void wayland_alloc_buffer(void);
static void wayland_free_buffer(void);
static void wayland_handle_key(uint32_t keycode, uint32_t key_state, uint32_t time_ms);
static void wayland_mouse_button(int button, int px, int py, unsigned int xmods, uint64_t click_ms);

// No-op listeners for events goatty does not act on. wayland-client aborts
// if a listener slot for an event active at the bound interface version is
// NULL, so every event of every interface we listen to needs a function.
static void wl_seat_name_cb(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}
static void wl_kb_repeat_info_cb(void *data, struct wl_keyboard *kb, int32_t rate, int32_t delay) {
    (void)data; (void)kb;
    // Store repeat rate/delay for synthetic repeat generation (kitty approach)
    // If compositor doesn't send REPEATED events, we generate them ourselves
    wl_key_repeat_rate = rate;
    wl_key_repeat_delay = delay;
}
static void wl_ptr_frame_cb(void *data, struct wl_pointer *ptr) {
    (void)data; (void)ptr;
}
static void wl_ptr_axis_source_cb(void *data, struct wl_pointer *ptr, uint32_t src) {
    (void)data; (void)ptr;
    wl_axis_source = src;
}
static void wl_ptr_axis_stop_cb(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis) {
    (void)data; (void)ptr; (void)time; (void)axis;
}
static void wl_ptr_axis_discrete_cb(void *data, struct wl_pointer *ptr, uint32_t axis, int32_t discrete) {
    (void)data; (void)ptr; (void)axis;
    wl_axis_discrete = discrete;
}
static void wl_ptr_axis_rel_dir_cb(void *data, struct wl_pointer *ptr, uint32_t axis, uint32_t direction) {
    (void)data; (void)ptr; (void)axis; (void)direction;
}
static void wl_ptr_warp_cb(void *data, struct wl_pointer *ptr, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr; (void)sx; (void)sy;
}
static void xdg_top_configure_bounds_cb(void *data, struct xdg_toplevel *top, int32_t w, int32_t h) {
    (void)data; (void)top; (void)w; (void)h;
}
static void xdg_top_wm_capabilities_cb(void *data, struct xdg_toplevel *top, struct wl_array *caps) {
    (void)data; (void)top; (void)caps;
}

// ---- listener structs ----
static struct wl_registry_listener wl_registry_listeners = {
    .global = wl_registry_global,
    .global_remove = wl_registry_global_remove,
};
static struct xdg_wm_base_listener xdg_wm_base_listeners = { .ping = xdg_wm_base_ping };
static struct xdg_surface_listener xdg_surface_listeners = { .configure = xdg_surface_configure };
static struct xdg_toplevel_listener xdg_toplevel_listeners = {
    .configure = xdg_toplevel_configure,
    .close = xdg_toplevel_close,
    .configure_bounds = xdg_top_configure_bounds_cb,
    .wm_capabilities = xdg_top_wm_capabilities_cb,
};
static struct wl_seat_listener wl_seat_listeners = {
    .capabilities = wl_seat_capability,
    .name = wl_seat_name_cb,
};
static struct wl_keyboard_listener wl_kb_listeners = {
    .keymap = wl_kb_keymap, .key = wl_kb_key, .modifiers = wl_kb_modifiers,
    .enter = wl_kb_enter, .leave = wl_kb_leave,
    .repeat_info = wl_kb_repeat_info_cb,
};
static struct wl_pointer_listener wl_ptr_listeners = {
    .enter = wl_ptr_enter, .leave = wl_ptr_leave, .motion = wl_ptr_motion,
    .button = wl_ptr_button, .axis = wl_ptr_axis,
    .frame = wl_ptr_frame_cb,
    .axis_source = wl_ptr_axis_source_cb,
    .axis_stop = wl_ptr_axis_stop_cb,
    .axis_discrete = wl_ptr_axis_discrete_cb,
    .axis_relative_direction = wl_ptr_axis_rel_dir_cb,
    .warp = wl_ptr_warp_cb,
};
static struct wl_buffer_listener wl_buf_listeners = { .release = wl_buf_release };

// ---- Wayland clipboard callbacks ----
static void wl_data_source_target(void *data, struct wl_data_source *src, const char *mime) {
    (void)data; (void)src; (void)mime;
    // We only support text/plain
}

static void wl_data_source_send(void *data, struct wl_data_source *src, const char *mime, int32_t fd) {
    (void)data; (void)src;
    if (strcmp(mime, "text/plain") != 0 || !wl_clip_text) {
        close(fd);
        return;
    }
    // Send the clipboard text
    ssize_t written = write(fd, wl_clip_text, wl_clip_text_len);
    (void)written;
    close(fd);
}

static void wl_data_source_cancelled_cb(void *data, struct wl_data_source *src) {
    (void)data; (void)src;
    if (wl_clip_src) {
        wl_data_source_destroy(wl_clip_src);
        wl_clip_src = NULL;
    }
}

static void wl_data_source_dnd_drop(void *data, struct wl_data_source *src) {
    (void)data; (void)src;
}

static struct wl_data_source_listener wl_data_source_listeners = {
    .target = wl_data_source_target,
    .send = wl_data_source_send,
    .cancelled = wl_data_source_cancelled_cb,
    .dnd_drop_performed = wl_data_source_dnd_drop,
};

// ---- clipboard offer tracking -------------------------------------------------
// The .offer event of a wl_data_offer announces each mime type it provides.
// Hyprland announces them right after the data_offer event — i.e. before the
// selection event that confirms the offer — so the listener is attached in
// data_offer_cb and announcements racing ahead of the selection are parked in
// wl_mime_pending_offer.
static struct wl_data_offer *wl_mime_pending_offer = NULL;  // announced text/plain early
static struct wl_data_offer *wl_mime_listened = NULL;       // offer the mime listener is on

static void wl_data_offer_mime_cb(void *data, struct wl_data_offer *offer, const char *mime) {
    (void)data;
    if (strcmp(mime, "text/plain") != 0) return;
    if (offer == wl_clip_offer) {
        wl_offer_has_text = 1;
    } else {
        wl_mime_pending_offer = offer;
    }
}
static void wl_data_offer_action_cb(void *data, struct wl_data_offer *offer, uint32_t serial) {
    (void)data; (void)offer; (void)serial;
}
static void wl_data_offer_source_actions_cb(void *data, struct wl_data_offer *offer, uint32_t actions) {
    (void)data; (void)offer; (void)actions;
}
static struct wl_data_offer_listener wl_data_offer_listeners = {
    .offer = wl_data_offer_mime_cb,
    .action = wl_data_offer_action_cb,
    .source_actions = wl_data_offer_source_actions_cb,
};

static void wl_data_offer_attach_listener(struct wl_data_offer *offer) {
    if (offer && offer != wl_mime_listened) {
        wl_data_offer_add_listener(offer, &wl_data_offer_listeners, NULL);
        wl_mime_listened = offer;
    }
}

// Hyprland delivers the clipboard offer through data_offer AND selection (the
// same object); mime announcements may arrive in between. data_offer_cb only
// arms the mime listener — selection_cb owns the offer.
static void wl_data_device_data_offer_cb(void *data, struct wl_data_device *dev, struct wl_data_offer *offer) {
    (void)data; (void)dev;
    wl_data_offer_attach_listener(offer);
}
static void wl_data_device_enter_cb(void *data, struct wl_data_device *dev, uint32_t serial, struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer) {
    (void)data; (void)dev; (void)serial; (void)surface; (void)x; (void)y; (void)offer;
}
static void wl_data_device_leave_cb(void *data, struct wl_data_device *dev) { (void)data; (void)dev; }
static void wl_data_device_motion_cb(void *data, struct wl_data_device *dev, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)dev; (void)time; (void)x; (void)y;
}
static void wl_data_device_drop_cb(void *data, struct wl_data_device *dev) { (void)data; (void)dev; }
// selection fires when the clipboard changes — and once, with the current
// state, when the data device is bound. This is the paste source.
// Guard against the same offer object being re-announced: destroying and
// re-storing it would leave a dangling proxy (and re-add a listener to a
// destroyed object), corrupting libwayland's state.
static void wl_data_device_selection_cb(void *data, struct wl_data_device *dev, struct wl_data_offer *offer) {
    (void)data; (void)dev;
    if (wl_clip_offer == offer) return;
    if (wl_clip_offer) {
        wl_data_offer_destroy(wl_clip_offer);
        if (wl_clip_offer == wl_mime_listened) wl_mime_listened = NULL;
    }
    wl_clip_offer = offer;
    wl_offer_has_text = 0;
    if (offer) {
        wl_data_offer_attach_listener(offer);
        // mime announcements raced ahead of this event (Hyprland)
        if (offer == wl_mime_pending_offer) wl_offer_has_text = 1;
    }
    wl_mime_pending_offer = NULL;
}
static struct wl_data_device_listener wl_data_device_listeners = {
    .data_offer = wl_data_device_data_offer_cb,
    .enter = wl_data_device_enter_cb,
    .leave = wl_data_device_leave_cb,
    .motion = wl_data_device_motion_cb,
    .drop = wl_data_device_drop_cb,
    .selection = wl_data_device_selection_cb,
};

// ---- clipboard paste receive ---------------------------------------------------
static void wl_paste_finish(void) {
    if (wl_paste_bracket) {
        pty_write(pty_master, "\x1b[201~", 6);
        wl_paste_bracket = 0;
    }
    if (wl_paste_fd >= 0) { close(wl_paste_fd); wl_paste_fd = -1; }
    wl_paste_done = 0;
}

// Push buffered paste bytes into the pty; retries while the pty is full.
static void wl_paste_flush(void) {
    while (wl_paste_buf_len > 0) {
        ssize_t w = write(pty_master, wl_paste_buf, wl_paste_buf_len);
        if (w > 0) {
            memmove(wl_paste_buf, wl_paste_buf + w, wl_paste_buf_len - (size_t)w);
            wl_paste_buf_len -= (size_t)w;
            continue;
        }
        break;  // EAGAIN/error: keep the remainder for the next loop pass
    }
    if (wl_paste_buf_len == 0 && wl_paste_done) wl_paste_finish();
}

static void wl_paste_read(void) {
    if (wl_paste_fd < 0) return;
    char buf[16384];
    ssize_t n = read(wl_paste_fd, buf, sizeof(buf));
    if (n > 0) {
        if (wl_paste_buf_len + (size_t)n > wl_paste_buf_cap) {
            size_t nc = wl_paste_buf_cap ? wl_paste_buf_cap : 65536;
            while (nc < wl_paste_buf_len + (size_t)n) nc *= 2;
            char *nb = realloc(wl_paste_buf, nc);
            if (!nb) { wl_paste_done = 1; wl_paste_flush(); return; }
            wl_paste_buf = nb;
            wl_paste_buf_cap = nc;
        }
        memcpy(wl_paste_buf + wl_paste_buf_len, buf, (size_t)n);
        wl_paste_buf_len += (size_t)n;
        wl_paste_flush();
    } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        wl_paste_done = 1;
        wl_paste_flush();
    }
}

// Ask an offer to send us its text/plain content over a pipe; the pipe fd is
// polled in the main loop until EOF.
static void wl_paste_begin(void *offer_src, void (*receive)(void *, const char *, int32_t)) {
    int fds[2];
    if (pipe(fds) != 0) return;
    int fl = fcntl(fds[0], F_GETFL);
    if (fl >= 0) fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);
    receive(offer_src, "text/plain", fds[1]);
    close(fds[1]);  // keep only the read end; EOF arrives when the source closes
    wl_paste_fd = fds[0];
    wl_paste_done = 0;
    if (bracketed_paste) {
        pty_write(pty_master, "\x1b[200~", 6);
        wl_paste_bracket = 1;
    }
    if (wl_dpy) wl_display_flush(wl_dpy);
}

static void wl_data_offer_receive_cb(struct wl_data_offer *offer, const char *mime, int32_t fd) {
    wl_data_offer_receive(offer, mime, fd);
}

static void wayland_paste_clipboard(void) {
    if (wl_paste_fd >= 0) return;  // already pasting
    if (!wl_clip_offer || !wl_offer_has_text) return;
    wl_paste_begin(wl_clip_offer, (void (*)(void *, const char *, int32_t))wl_data_offer_receive_cb);
}

#ifdef HAVE_PRIMARY_SELECTION
// ---- primary selection (zwp_primary_selection) ---------------------------------
static void wl_prim_source_send(void *data, struct zwp_primary_selection_source_v1 *src, const char *mime, int32_t fd) {
    (void)data; (void)src;
    if (strcmp(mime, "text/plain") != 0 || !wl_prim_text) {
        if (fd >= 0) close(fd);
        return;
    }
    ssize_t written = write(fd, wl_prim_text, wl_prim_text_len);
    (void)written;
    close(fd);
}
static void wl_prim_source_cancelled(void *data, struct zwp_primary_selection_source_v1 *src) {
    (void)data; (void)src;
    if (wl_prim_src) {
        zwp_primary_selection_source_v1_destroy(wl_prim_src);
        wl_prim_src = NULL;
    }
}
static struct zwp_primary_selection_source_v1_listener wl_prim_source_listeners = {
    .send = wl_prim_source_send,
    .cancelled = wl_prim_source_cancelled,
};

static void wl_prim_offer_mime_cb(void *data, struct zwp_primary_selection_offer_v1 *offer, const char *mime) {
    (void)data; (void)offer;
    if (strcmp(mime, "text/plain") == 0) wl_prim_has_text = 1;
}
static struct zwp_primary_selection_offer_v1_listener wl_prim_offer_listeners = {
    .offer = wl_prim_offer_mime_cb,
};

static void wl_prim_offer_reset(void) {
    if (wl_prim_offer) {
        zwp_primary_selection_offer_v1_destroy(wl_prim_offer);
        wl_prim_offer = NULL;
    }
    wl_prim_has_text = 0;
}

// data_offer introduces the new primary-selection offer (mime .offer events
// follow). Mirrors foot: the offer is stored HERE.
static void wl_prim_device_data_offer_cb(void *data, struct zwp_primary_selection_device_v1 *dev, struct zwp_primary_selection_offer_v1 *offer) {
    (void)data; (void)dev;
    wl_prim_offer_reset();
    wl_prim_offer = offer;
    if (offer) zwp_primary_selection_offer_v1_add_listener(offer, &wl_prim_offer_listeners, NULL);
}

// selection confirms the offer introduced by data_offer — the SAME object —
// or carries NULL when the primary selection was cleared. It must never
// destroy/re-store the offer again (that was a use-after-free).
static void wl_prim_device_selection_cb(void *data, struct zwp_primary_selection_device_v1 *dev, struct zwp_primary_selection_offer_v1 *offer) {
    (void)data; (void)dev;
    if (offer == NULL)
        wl_prim_offer_reset();
}
static struct zwp_primary_selection_device_v1_listener wl_prim_dev_listeners = {
    .data_offer = wl_prim_device_data_offer_cb,
    .selection = wl_prim_device_selection_cb,
};

static void wl_prim_offer_receive_cb(struct zwp_primary_selection_offer_v1 *offer, const char *mime, int32_t fd) {
    zwp_primary_selection_offer_v1_receive(offer, mime, fd);
}

// Middle-click paste: prefer PRIMARY, fall back to the clipboard when the
// compositor does not implement zwp_primary_selection.
static void wayland_paste_primary_or_clipboard(void) {
    if (wl_paste_fd >= 0) return;
#ifdef HAVE_PRIMARY_SELECTION
    if (wl_prim_offer && wl_prim_has_text) {
        wl_paste_begin(wl_prim_offer, (void (*)(void *, const char *, int32_t))wl_prim_offer_receive_cb);
        return;
    }
#endif
    wayland_paste_clipboard();
}

static void wayland_copy_primary(void) {
#ifdef HAVE_PRIMARY_SELECTION
    if (!wl_prim_dev || !sel_text) return;
    if (wl_prim_src) {
        zwp_primary_selection_source_v1_destroy(wl_prim_src);
        wl_prim_src = NULL;
    }
    free(wl_prim_text);
    wl_prim_text = NULL;
    wl_prim_text_len = 0;
    wl_prim_src = zwp_primary_selection_device_manager_v1_create_source(wl_prim_mgr);
    if (!wl_prim_src) return;
    zwp_primary_selection_source_v1_add_listener(wl_prim_src, &wl_prim_source_listeners, NULL);
    zwp_primary_selection_source_v1_offer(wl_prim_src, "text/plain");
    wl_prim_text = strdup(sel_text);
    wl_prim_text_len = sel_text ? strlen(sel_text) : 0;
    zwp_primary_selection_device_v1_set_selection(wl_prim_dev, wl_prim_src, wl_last_serial);
#endif
}
#else
static void wayland_copy_primary(void) {}
static void wayland_paste_primary_or_clipboard(void) { wayland_paste_clipboard(); }
#endif

// Wayland clipboard copy: set the current selection as the clipboard
static void wayland_copy_selection(void) {
    if (!wl_data_dev || !sel_text) return;

    // Destroy previous source if any
    if (wl_clip_src) {
        wl_data_source_destroy(wl_clip_src);
        wl_clip_src = NULL;
    }
    // Free previous clipboard text
    free(wl_clip_text);
    wl_clip_text = NULL;
    wl_clip_text_len = 0;

    // Create new data source
    wl_clip_src = wl_data_device_manager_create_data_source(wl_data_device_mgr);
    if (wl_clip_src) {
        wl_data_source_add_listener(wl_clip_src, &wl_data_source_listeners, NULL);
        wl_data_source_offer(wl_clip_src, "text/plain");
        // Store the text for the send callback
        wl_clip_text = strdup(sel_text);
        wl_clip_text_len = sel_text ? strlen(sel_text) : 0;
        // Set as clipboard selection
        wl_data_device_set_selection(wl_data_dev, wl_clip_src, wl_last_serial);
    }
}

// Release all clipboard/paste resources (called from cleanup_resources).
static void wayland_free_clipboard(void) {
    if (wl_paste_fd >= 0) { close(wl_paste_fd); wl_paste_fd = -1; }
    free(wl_paste_buf); wl_paste_buf = NULL;
    wl_paste_buf_len = wl_paste_buf_cap = 0;
    wl_paste_bracket = 0;
    if (wl_clip_offer) { wl_data_offer_destroy(wl_clip_offer); wl_clip_offer = NULL; }
    wl_mime_pending_offer = NULL;
    wl_mime_listened = NULL;
    if (wl_clip_src) { wl_data_source_destroy(wl_clip_src); wl_clip_src = NULL; }
    free(wl_clip_text); wl_clip_text = NULL;
#ifdef HAVE_PRIMARY_SELECTION
    if (wl_prim_offer) { zwp_primary_selection_offer_v1_destroy(wl_prim_offer); wl_prim_offer = NULL; }
    if (wl_prim_src) { zwp_primary_selection_source_v1_destroy(wl_prim_src); wl_prim_src = NULL; }
    free(wl_prim_text); wl_prim_text = NULL;
#endif
}

// ---- registry / xdg / seat callbacks ----
static void wl_registry_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    (void)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        wl_compositor = wl_registry_bind(reg, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        wl_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        xdg_wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(xdg_wm_base, &xdg_wm_base_listeners, NULL);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        wl_seat = wl_registry_bind(reg, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(wl_seat, &wl_seat_listeners, NULL);
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0) {
        wl_data_device_mgr = wl_registry_bind(reg, name, &wl_data_device_manager_interface, version < 3 ? version : 3);
        // If the seat is already available, create the data device now. (The seat
        // capability handler also creates it; this covers the case where the
        // manager is advertised after the seat capabilities were already set.)
        if (wl_data_device_mgr && wl_seat && !wl_data_dev) {
            wl_data_dev = wl_data_device_manager_get_data_device(wl_data_device_mgr, wl_seat);
            if (wl_data_dev) wl_data_device_add_listener(wl_data_dev, &wl_data_device_listeners, NULL);
        }
#ifdef HAVE_PRIMARY_SELECTION
    } else if (strcmp(iface, zwp_primary_selection_device_manager_v1_interface.name) == 0) {
        wl_prim_mgr = wl_registry_bind(reg, name, &zwp_primary_selection_device_manager_v1_interface,
                                       version < 1 ? version : 1);
        if (wl_prim_mgr && wl_seat && !wl_prim_dev) {
            wl_prim_dev = zwp_primary_selection_device_manager_v1_get_device(wl_prim_mgr, wl_seat);
            if (wl_prim_dev) zwp_primary_selection_device_v1_add_listener(wl_prim_dev, &wl_prim_dev_listeners, NULL);
        }
#endif
    }
}
static void wl_registry_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static void xdg_wm_base_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(base, serial);
}

static void xdg_surface_configure(void *data, struct xdg_surface *surf, uint32_t serial) {
    (void)data;
    xdg_surface_ack_configure(surf, serial);
    if (wl_surf) wl_surface_commit(wl_surf);
}

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
    (void)data; (void)top; (void)states;
    if (w <= 0 || h <= 0) return;
    // resize_terminal takes pixel dims; it reflows cols/rows + reallocs pixels[]
    resize_terminal(w, h);
    // resize_terminal no-ops when the size is unchanged, which would skip
    // framebuffer allocation on the very first configure; guarantee it.
    if (!pixels) init_framebuffer(win_w, win_h);
    if (!wl_slots[0].buf || wl_buf_w != win_w || wl_buf_h != win_h) wayland_alloc_buffer();
    dirty_all = 1;
    wl_have_size = 1;
}
static void xdg_toplevel_close(void *data, struct xdg_toplevel *top) {
    (void)data; (void)top;
    wl_running = 0;
}

static void wl_seat_capability(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    wl_seat_caps = caps;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wl_kb) {
        wl_kb = wl_seat_get_keyboard(seat);
        if (wl_kb) wl_keyboard_add_listener(wl_kb, &wl_kb_listeners, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !wl_ptr) {
        wl_ptr = wl_seat_get_pointer(seat);
        if (wl_ptr) wl_pointer_add_listener(wl_ptr, &wl_ptr_listeners, NULL);
    }
    // Create data device for clipboard support
    if (wl_data_device_mgr && !wl_data_dev) {
        wl_data_dev = wl_data_device_manager_get_data_device(wl_data_device_mgr, seat);
        if (wl_data_dev) wl_data_device_add_listener(wl_data_dev, &wl_data_device_listeners, NULL);
    }
#ifdef HAVE_PRIMARY_SELECTION
    // Primary-selection device for middle-click paste
    if (wl_prim_mgr && !wl_prim_dev) {
        wl_prim_dev = zwp_primary_selection_device_manager_v1_get_device(wl_prim_mgr, seat);
        if (wl_prim_dev) zwp_primary_selection_device_v1_add_listener(wl_prim_dev, &wl_prim_dev_listeners, NULL);
    }
#endif
    if (debug_wl) fprintf(stderr, "goatty: wl seat caps=0x%x kb=%p ptr=%p\n",
                          caps, (void *)wl_kb, (void *)wl_ptr);
}

// ---- keyboard callbacks ----
static void wl_kb_keymap(void *data, struct wl_keyboard *kb, uint32_t format, int32_t fd, uint32_t size) {
    (void)data; (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { if (fd >= 0) close(fd); return; }
    if (xkb_map)   { xkb_keymap_unref(xkb_map);   xkb_map = NULL; }
    if (xkb_state) { xkb_state_unref(xkb_state);  xkb_state = NULL; }
    // xkbcommon has no from_fd constructor; map the fd and compile from the
    // string, exactly like kitty's GLFW Wayland backend.
    char *map_str = mmap(NULL, (size_t)size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map_str == MAP_FAILED) {
        if (debug_wl) fprintf(stderr, "goatty: wl keymap mmap failed (size %u)\n", size);
        if (fd >= 0) close(fd);
        return;
    }
    if (xkb_map)   { xkb_keymap_unref(xkb_map);  xkb_map = NULL; }
    if (xkb_state) { xkb_state_unref(xkb_state); xkb_state = NULL; }
    xkb_map = xkb_keymap_new_from_string(xkb_ctx, map_str,
                                          XKB_KEYMAP_FORMAT_TEXT_V1,
                                          XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (xkb_map) xkb_state = xkb_state_new(xkb_map);
    munmap(map_str, (size_t)size);
    if (fd >= 0) close(fd);
    if (debug_wl) fprintf(stderr, "goatty: wl keymap fmt=%u size=%u -> map=%p state=%p\n",
                          format, size, (void *)xkb_map, (void *)xkb_state);
}
static void wl_kb_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)data; (void)kb;
    wl_last_serial = serial;  // Track for clipboard set_selection
    if (debug_wl) fprintf(stderr, "goatty: wl key kc=%u state=%u\n", key, state);
    wayland_handle_key(key, state, time);
}
static void wl_kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t group) {
    (void)data; (void)kb; (void)serial;
    if (xkb_state) xkb_state_update_mask(xkb_state, dep, lat, loc, group, 0, 0);
}
static void wl_kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surf, struct wl_array *keys) {
    (void)data; (void)kb; (void)serial; (void)surf; (void)keys;
    last_focus_us = get_time_us();
    if (focus_tracking && pty_master >= 0 && !replay_mode)
        pty_write(pty_master, "\x1b[I", 3);
}
static void wl_kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *surf) {
    (void)data; (void)kb; (void)serial; (void)surf;
    if (focus_tracking && pty_master >= 0 && !replay_mode)
        pty_write(pty_master, "\x1b[O", 3);
}

// ---- buffer release ----
// data points at the owning slot's released flag (see wayland_alloc_buffer)
static void wl_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    if (data) *(int *)data = 1;
}

// ---- frame callback pacing ----
static void wl_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data; (void)time;
    wl_frame_pending = 0;
    if (wl_frame_cb == cb) wl_frame_cb = NULL;
    if (cb) wl_callback_destroy(cb);
}
static const struct wl_callback_listener wl_frame_listener = { .done = wl_frame_done };

// ---- shm buffer management ----
static void wayland_free_buffer(void) {
    for (int i = 0; i < WL_NUM_BUFFERS; i++) {
        WlBufSlot *s = &wl_slots[i];
        if (s->buf)  { wl_buffer_destroy(s->buf);     s->buf = NULL; }
        if (s->pool) { wl_shm_pool_destroy(s->pool);  s->pool = NULL; }
        if (s->map && s->map != MAP_FAILED)
            munmap(s->map, (size_t)wl_buf_stride * (size_t)wl_buf_h);
        s->map = NULL;
        if (s->fd >= 0) { close(s->fd); s->fd = -1; }
        s->released = 1;
    }
    wl_buf_w = wl_buf_h = wl_buf_stride = 0;
    wl_last_present_slot = -1;
}

static void wayland_alloc_buffer(void) {
    if (win_w <= 0 || win_h <= 0 || !wl_shm) return;
    wayland_free_buffer();
    wl_buf_stride = win_w * 4;
    size_t size = (size_t)wl_buf_stride * (size_t)win_h;
    for (int i = 0; i < WL_NUM_BUFFERS; i++) {
        WlBufSlot *s = &wl_slots[i];
        char label[32];
        snprintf(label, sizeof(label), "goatty-shm-%d", i);
        s->fd = wl_memfd(label);
        if (s->fd < 0) {
            char tmpl[] = "/tmp/goatty-shm-XXXXXX";
            s->fd = mkstemp(tmpl);
            if (s->fd >= 0) unlink(tmpl);
        }
        if (s->fd < 0) { fprintf(stderr, "goatty: cannot create shm buffer fd\n"); wayland_free_buffer(); return; }
        if (ftruncate(s->fd, (off_t)size) != 0) {
            perror("goatty: ftruncate"); close(s->fd); s->fd = -1; wayland_free_buffer(); return;
        }
        s->map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0);
        if (s->map == MAP_FAILED) {
            perror("goatty: mmap"); s->map = NULL; close(s->fd); s->fd = -1; wayland_free_buffer(); return;
        }
        s->pool = wl_shm_create_pool(wl_shm, s->fd, (int32_t)size);
        if (!s->pool) { wayland_free_buffer(); return; }
        s->buf = wl_shm_pool_create_buffer(s->pool, 0, (int32_t)win_w, (int32_t)win_h,
                                           (int32_t)wl_buf_stride, WL_SHM_FORMAT_XRGB8888);
        if (!s->buf) { wayland_free_buffer(); return; }
        wl_buffer_add_listener(s->buf, &wl_buf_listeners, &s->released);
        s->released = 1;
        memset(s->map, 0, size);
    }
    // Dimensions are only published once every slot exists: callers compare
    // win_w/h against these to decide whether a (re)allocation is needed.
    wl_buf_w = win_w; wl_buf_h = win_h;
    present_force_full = 1;   // fresh zeroed slots: first commit must be full-frame
}

static void wayland_set_title(const char *title) {
    if (xdg_top) xdg_toplevel_set_title(xdg_top, title);
}

// ---- connect + surface setup; blocks until the first configure ----
static void wayland_init(const char *title) {
    wl_dpy = wl_display_connect(NULL);
    if (!wl_dpy) { fprintf(stderr, "goatty: cannot connect to Wayland display\n"); return; }
    // The xkb context must exist before the registry roundtrip: binding the
    // seat delivers the keyboard keymap event during that roundtrip.
    xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    debug_wl = getenv("GOATTY_DEBUG_WAYLAND") != NULL;
    wl_registry = wl_display_get_registry(wl_dpy);
    wl_registry_add_listener(wl_registry, &wl_registry_listeners, NULL);
    wl_display_roundtrip(wl_dpy);
    if (!wl_compositor || !wl_shm || !xdg_wm_base || !wl_seat) {
        fprintf(stderr, "goatty: compositor is missing required Wayland globals\n");
        return;
    }
    wl_surf = wl_compositor_create_surface(wl_compositor);
    xdg_surf = xdg_wm_base_get_xdg_surface(xdg_wm_base, wl_surf);
    xdg_surface_add_listener(xdg_surf, &xdg_surface_listeners, NULL);
    xdg_top = xdg_surface_get_toplevel(xdg_surf);
    xdg_toplevel_add_listener(xdg_top, &xdg_toplevel_listeners, NULL);
    xdg_toplevel_set_title(xdg_top, (title && *title) ? title : "Goatty");
    xdg_toplevel_set_app_id(xdg_top, "goatty");
    wl_surface_commit(wl_surf);
    while (!wl_have_size && wl_running) {
        if (wl_display_dispatch(wl_dpy) < 0) break;
    }
}

// ---- pointer / mouse handling (mirrors the X11 ButtonPress/Release/Motion) ----
// Translate the current xkb modifier state into the X11 mask bits the shared
// mouse-reporting code expects.
static unsigned int wayland_x11_mods(void) {
    unsigned int m = 0;
    if (!xkb_state) return 0;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_SHIFT,   XKB_STATE_MODS_EFFECTIVE)) m |= ShiftMask;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE)) m |= ControlMask;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_MOD1,    XKB_STATE_MODS_EFFECTIVE)) m |= Mod1Mask;
    return m;
}

static void wayland_mouse_button(int button, int px, int py, unsigned int xmods, uint64_t click_ms) {
    if (replay_mode) return;
    int c = (px - padding_x) / char_w;
    int r = (py - padding_y) / char_h;
    if (c < 0) c = 0;
    if (c >= cols) c = cols - 1;
    if (r < 0) r = 0;
    if (r >= rows) r = rows - 1;

    if (mouse_mode != MOUSE_MODE_OFF && !(xmods & ShiftMask)) {
        int btn = (button == 0) ? 0 : (button == 1) ? 1 : (button == 2) ? 2 : -1;
        if (btn >= 0) send_mouse_event(btn, c, r, xmods, 0);
        return;
    }

    if (button == 0) {  // left: click counting, word/line select, click-to-move
        if (click_ms - last_click_time < 350 && abs(c - last_click_c) <= 1 && r == last_click_r)
            click_count++;
        else
            click_count = 1;
        last_click_time = (Time)click_ms;
        last_click_c = c;
        last_click_r = r;
        if (click_count == 2)      select_word_at(r, c);
        else if (click_count >= 3) select_line_at(r);
        else {
            int had_selection = sel_active && (sel_start_r != sel_end_r || sel_start_c != sel_end_c);
            sel_active = 1;
            sel_start_c = sel_end_c = c;
            sel_start_r = sel_end_r = r;
            dirty_all = 1;
            if (!had_selection) move_cursor_to_click(c, r);
        }
    }
    // button == 1 (middle): paste the primary selection (falls back to the
    // clipboard when the compositor lacks zwp_primary_selection)
    if (button == 1) {
        wayland_paste_primary_or_clipboard();
    }
}

static void wayland_mouse_motion(int px, int py, unsigned int xmods) {
    if (replay_mode) return;
    int c = (px - padding_x) / char_w;
    int r = (py - padding_y) / char_h;
    if (c < 0) c = 0;
    if (c >= cols) c = cols - 1;
    if (r < 0) r = 0;
    if (r >= rows) r = rows - 1;

    if (mouse_mode != MOUSE_MODE_OFF && !(xmods & ShiftMask)) {
        if (mouse_mode == MOUSE_MODE_BUTTON_EVENT && !(wl_btn_mask & 7)) return;
        int btn = 32;
        if      (wl_btn_mask & 1) btn += 0;
        else if (wl_btn_mask & 2) btn += 1;
        else if (wl_btn_mask & 4) btn += 2;
        else                      btn += 3;
        send_mouse_event(btn, c, r, xmods, 0);
        return;
    }

    if (sel_active) {  // drag-extend the selection
        if (c != sel_end_c || r != sel_end_r) {
            sel_end_c = c;
            sel_end_r = r;
            dirty_all = 1;
        }
    }
}

static void wayland_mouse_release(int button, int px, int py, unsigned int xmods) {
    if (replay_mode) return;
    int c = (px - padding_x) / char_w;
    int r = (py - padding_y) / char_h;
    if (c < 0) c = 0;
    if (c >= cols) c = cols - 1;
    if (r < 0) r = 0;
    if (r >= rows) r = rows - 1;

    if (mouse_mode != MOUSE_MODE_OFF && !(xmods & ShiftMask)) {
        int btn = (button == 0) ? 0 : (button == 1) ? 1 : (button == 2) ? 2 : -1;
        if (btn >= 0) send_mouse_event(btn, c, r, xmods, 1);
        return;
    }

    if (button == 0 && sel_active) {
        sel_active = 0;
        sel_end_c = c;
        sel_end_r = r;
        if (sel_start_c == sel_end_c && sel_start_r == sel_end_r) {
            sel_start_r = sel_start_c = sel_end_r = sel_end_c = -1;
        } else {
            copy_selection_text();
        }
        dirty_all = 1;
    }
}

static void wl_ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr; (void)serial; (void)surf;
    wl_ptr_fx = wl_fixed_to_double(sx);
    wl_ptr_fy = wl_fixed_to_double(sy);
}
static void wl_ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surf) {
    (void)data; (void)ptr; (void)serial; (void)surf;
    wl_btn_mask = 0;
}
static void wl_ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr; (void)time;
    wl_ptr_fx = wl_fixed_to_double(sx);
    wl_ptr_fy = wl_fixed_to_double(sy);
    wayland_mouse_motion((int)wl_ptr_fx, (int)wl_ptr_fy, wayland_x11_mods());
}
static void wl_ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)data; (void)ptr;
    wl_last_serial = serial;  // Track for clipboard set_selection
    int btn = -1;
    if      (button == 0x110) btn = 0;  // BTN_LEFT
    else if (button == 0x112) btn = 1;  // BTN_MIDDLE
    else if (button == 0x111) btn = 2;  // BTN_RIGHT
    if (btn < 0) return;
    unsigned int xmods = wayland_x11_mods();
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        wl_btn_mask |= (1 << btn);
        wayland_mouse_button(btn, (int)wl_ptr_fx, (int)wl_ptr_fy, xmods, (uint64_t)time);
    } else {
        wl_btn_mask &= ~(1 << btn);
        wayland_mouse_release(btn, (int)wl_ptr_fx, (int)wl_ptr_fy, xmods);
    }
}
static void wl_ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)ptr; (void)time;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || replay_mode) return;
    double v = wl_fixed_to_double(value);
    if (v == 0) return;

    // Scroll amount model (mirrors kitty via GLFW's Wayland backend):
    //  - discrete wheel events (axis_discrete set, or source=wheel) are
    //    stepped: one event per detent, 3 lines (same as X11 Button4/5).
    //  - finger/touchpad/continuous sources emit values in the coordinate
    //    space of motion events (pixels): accumulate them and scroll whole
    //    lines, keeping the sub-cell remainder (kitty's HIGHRES model). This
    //    is what makes touchpad scrolling smooth instead of jumpy.
    int amount;  // lines toward the newest content (>0 = toward newest)
    if (wl_axis_discrete != 0 || wl_axis_source == WL_POINTER_AXIS_SOURCE_WHEEL) {
        amount = (v > 0) ? 3 : -3;
        wl_scroll_pending = 0;
    } else {
        wl_scroll_pending += v;
        if (char_h <= 0) return;
        amount = (int)(wl_scroll_pending / char_h);  // truncate toward zero
        if (amount != 0) {
            wl_scroll_pending -= (double)amount * char_h;
        } else if (fabs(wl_scroll_pending) >= char_h / 2.0) {
            // slow scrolls must still move: once half a cell has accumulated,
            // force one line (kitty's minimum-lines behaviour)
            amount = (wl_scroll_pending > 0) ? 1 : -1;
            wl_scroll_pending = 0;
        } else {
            wl_axis_discrete = 0;  // consume: next detent sends its own
            return;
        }
    }
    wl_axis_discrete = 0;  // consume: the next detent/tick sends its own
    if (amount == 0) return;

    // Forward the wheel to the app when it has mouse tracking enabled —
    // same rule as button events, Shift bypasses per xterm convention.
    // Previously this path ignored mouse_mode entirely, so TUIs with mouse
    // support never saw wheel events and goatty's synthesized arrows (or
    // scrollback scrolling) moved their cursor instead.
    {
        unsigned int axmods = wayland_x11_mods();
        if (mouse_mode != MOUSE_MODE_OFF && !(axmods & ShiftMask)) {
            int c = (int)((wl_ptr_fx - padding_x) / char_w);
            int r = (int)((wl_ptr_fy - padding_y) / char_h);
            if (c < 0) c = 0;
            if (c >= cols) c = cols - 1;
            if (r < 0) r = 0;
            if (r >= rows) r = rows - 1;
            // xterm pairing: toward-older (amount<0) = wheel-up = button 64;
            // toward-newest (amount>0) = wheel-down = button 65. Matches the
            // X11 Button4/5 path and the arrow synthesis below.
            send_mouse_event(amount > 0 ? 65 : 64, c, r, axmods, 0);
            return;
        }
    }

    if (live_term.is_alt_screen) {
        // In alt-screen with no tracking: optionally synthesize Up/Down
        // arrows for line scrolling (opt-in; off = inert, like most terminals)
        if (alt_screen_wheel_arrows) {
            const char *seq = (amount > 0) ? "\x1b[B" : "\x1b[A";
            int reps = (amount > 0) ? amount : -amount;
            for (int i = 0; i < reps; i++) pty_write(pty_master, seq, 3);
        }
    } else {
        scroll_offset -= amount;
        if (scroll_offset > hist_count) scroll_offset = hist_count;
        if (scroll_offset < 0) scroll_offset = 0;
        dirty_all = 1;
    }
}

// ---- keyboard: xkbcommon -> shared encoder core ----
static void wayland_handle_key(uint32_t keycode, uint32_t key_state, uint32_t time_ms) {
    (void)time_ms;
    if (!xkb_state || !xkb_map || keycode >= 256) {
        if (debug_wl) fprintf(stderr, "goatty: wl key dropped state=%p map=%p kc=%u\n",
                              (void *)xkb_state, (void *)xkb_map, keycode);
        return;
    }
    // wl_keyboard delivers raw evdev codes; xkbcommon keymaps are indexed by
    // evdev+8 (the xkb/X11 keycode). kitty's GLFW backend applies the same +8.
    xkb_keycode_t xkc = (xkb_keycode_t)keycode + 8;
    int pressed = (key_state == WL_KEYBOARD_KEY_STATE_PRESSED || key_state == WL_KEYBOARD_KEY_STATE_REPEATED);
    int action;
    if (pressed) {
        // REPEATED state means this is an auto-repeat event
        action = (key_state == WL_KEYBOARD_KEY_STATE_REPEATED || wl_key_down[keycode]) ? KBD_ACT_REPEAT : KBD_ACT_PRESS;
        wl_key_down[keycode] = 1;
        // Start synthetic repeat tracking if compositor isn't sending repeats
        if (key_state == WL_KEYBOARD_KEY_STATE_PRESSED && wl_key_repeat_rate > 0) {
            wl_repeat_key = keycode;
            wl_repeat_next_us = get_time_us() + (wl_key_repeat_delay * 1000ULL);
        }
    } else {
        if (!wl_key_down[keycode]) return;   // release of a key we never saw pressed
        action = KBD_ACT_RELEASE;
        wl_key_down[keycode] = 0;
        // Stop synthetic repeat tracking
        if (wl_repeat_key == keycode) {
            wl_repeat_key = 0;
            wl_repeat_next_us = 0;
        }
    }
    xkb_state_update_key(xkb_state, xkc, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);

    unsigned int mods = 0;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_SHIFT,   XKB_STATE_MODS_EFFECTIVE)) mods |= KBD_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE)) mods |= KBD_MOD_CTRL;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_MOD1,    XKB_STATE_MODS_EFFECTIVE)) mods |= KBD_MOD_ALT;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_MOD4,    XKB_STATE_MODS_EFFECTIVE)) mods |= KBD_MOD_SUPER;
    if (xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_CAPS,    XKB_STATE_MODS_LOCKED))    mods |= KBD_MOD_CAPS;
    int numlock_on = xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_MOD2, XKB_STATE_MODS_LOCKED);
    if (numlock_on) mods |= KBD_MOD_NUMLOCK;

    int text_blocked = (mods & (KBD_MOD_CTRL | KBD_MOD_ALT | KBD_MOD_SUPER)) != 0;

    // base = level 0, shifted = level 1, cur = current level (xkbcommon keysym
    // values are numerically identical to X11 KeySyms, so the shared encoder's
    // functional/codepoint mapping works unchanged).
    xkb_layout_index_t layout = xkb_state_key_get_layout(xkb_state, xkc);
    const xkb_keysym_t *base_syms = NULL;
    const xkb_keysym_t *shift_syms = NULL;
    int nb = xkb_keymap_key_get_syms_by_level(xkb_map, xkc, layout, 0, &base_syms);
    int ns = xkb_keymap_key_get_syms_by_level(xkb_map, xkc, layout, 1, &shift_syms);
    KeySym base_ks    = (nb > 0 && base_syms)  ? (KeySym)base_syms[0]  : NoSymbol;
    KeySym shifted_ks = (ns > 0 && shift_syms) ? (KeySym)shift_syms[0] : NoSymbol;
    KeySym cur_ks     = (KeySym)xkb_state_key_get_one_sym(xkb_state, xkc);

    char kbuf[64];
    int klen = xkb_state_key_get_utf8(xkb_state, xkc, kbuf, sizeof(kbuf));
    if (klen < 0) klen = 0;
    kbuf[sizeof(kbuf) - 1] = '\0';

    if (debug_wl) fprintf(stderr, "goatty: wl key base=0x%lx shifted=0x%lx cur=0x%lx mods=%u num=%d tb=%d len=%d act=%d text='%s'\n",
                          (unsigned long)base_ks, (unsigned long)shifted_ks, (unsigned long)cur_ks,
                          mods, numlock_on, text_blocked, klen, action, klen > 0 ? kbuf : "");

    // Terminal-level keybindings (copy/paste, scrollback, zoom, replay, HUD)
    // behave identically under Wayland: route press events through the shared
    // handler before sending anything to the pty. Release events and modifier
    // keys go straight through, like the X11 backend.
    if (action != KBD_ACT_RELEASE && !is_modifier_keysym(cur_ks)) {
        unsigned int sym_mods = 0;
        if (mods & KBD_MOD_CTRL)  sym_mods |= BIND_MOD_CTRL;
        if (mods & KBD_MOD_SHIFT) sym_mods |= BIND_MOD_SHIFT;
        if (mods & KBD_MOD_ALT)   sym_mods |= BIND_MOD_ALT;
        if (mods & KBD_MOD_SUPER) sym_mods |= BIND_MOD_SUPER;
        if (handle_common_key(cur_ks, sym_mods, action)) return;
    }

    kbd_send_to_pty_core(base_ks, shifted_ks, cur_ks, mods, numlock_on, text_blocked,
                         kbuf, klen, action);
}

// ---- presentation: commit rendered rows from pixels[] into the shm buffer ----
static void wayland_present(void) {
    if (!wl_surf || !wl_slots[0].buf || !wl_slots[0].map) return;
    // Buffer (re)allocation happens on configure; nothing to copy until then.
    if (win_w != wl_buf_w || win_h != wl_buf_h) return;
    if (!rendered_since_commit && !present_force_full) return;

    // Extent of rows rendered since the last commit — recorded at draw time in
    // render_frame, so it can never diverge from what pixels[] actually holds.
    int first_r = -1, last_r = -1;
    for (int r = 0; r < rendered_rows_cap; r++) {
        if (rendered_rows[r]) { if (first_r < 0) first_r = r; last_r = r; }
    }
    // Vsync pacing: one commit per compositor frame callback, with a safety
    // valve so a lost or never-arriving callback cannot stall us forever.
    if (wl_frame_pending) {
        if (get_time_us() - wl_frame_req_us < 50000ULL) return;
        wl_frame_pending = 0;
        if (wl_frame_cb) { wl_callback_destroy(wl_frame_cb); wl_frame_cb = NULL; }
    }
    int slot = -1;
    // Prefer the buffer presented last: reusing it lets damage stay limited to
    // the rows rendered since its commit. Only rotate when that one is still
    // in flight with the compositor.
    if (wl_last_present_slot >= 0 && wl_last_present_slot < WL_NUM_BUFFERS) {
        WlBufSlot *p = &wl_slots[wl_last_present_slot];
        if (p->released && p->buf && p->map) slot = wl_last_present_slot;
    }
    if (slot < 0) {
        for (int i = 0; i < WL_NUM_BUFFERS; i++) {
            if (wl_slots[i].released && wl_slots[i].buf && wl_slots[i].map) { slot = i; break; }
        }
    }
    if (slot < 0) return;   // every buffer in flight: keep the record, retry next pass
    WlBufSlot *s = &wl_slots[slot];
    int rotate = (slot != wl_last_present_slot);
    // Copy policy (foot's rule): a buffer that is not the one presented
    // immediately before holds content older than the screen — copy the whole
    // frame and damage full height. Same-slot reuse copies exactly the rows
    // rendered since its last commit; everything else in it provably already
    // matches what is on screen.
    int do_full = present_force_full || rotate || first_r < 0;
    int y0, y1;
    if (do_full) {
        y0 = 0; y1 = win_h;
    } else {
        y0 = padding_y + first_r * char_h; if (y0 < 0) y0 = 0;
        y1 = padding_y + (last_r + 1) * char_h; if (y1 > win_h) y1 = win_h;
    }
    for (int y = y0; y < y1; y++) {
        memcpy(s->map + (size_t)y * (size_t)wl_buf_w,
               pixels + (size_t)y * (size_t)win_w,
               (size_t)win_w * sizeof(uint32_t));
    }
    s->released = 0;
    wl_surface_attach(wl_surf, s->buf, 0, 0);
    if (do_full) {
        wl_surface_damage_buffer(wl_surf, 0, 0, win_w, win_h);
    } else {
        wl_surface_damage_buffer(wl_surf, 0, y0, win_w, y1 - y0);
    }
    // Commit consumed the record: everything above is now on its way to screen.
    if (rendered_rows) memset(rendered_rows, 0, (size_t)rendered_rows_cap);
    rendered_since_commit = 0;
    present_force_full = 0;
    wl_last_present_slot = slot;
    wl_surface_commit(wl_surf);
    wl_display_flush(wl_dpy);
    last_blit_us = get_time_us();
    // Request the next frame callback so further commits stay paced to the
    // compositor refresh instead of firing as fast as we can write pixels.
    if (!wl_frame_cb) {
        wl_frame_cb = wl_surface_frame(wl_surf);
        if (wl_frame_cb) {
            wl_callback_add_listener(wl_frame_cb, &wl_frame_listener, NULL);
            wl_frame_pending = 1;
            wl_frame_req_us = last_blit_us;
        }
    }
}

// ---- event loop; mirrors the X11 loop. Returns child_alive (1 = shell still
// running, so the caller should cleanup_resources(pid); 0 = it was reaped). ----
static int wayland_run(pid_t child_pid) {
    struct pollfd fds[3];
    fds[0].fd = pty_master;
    fds[0].events = POLLIN;
    fds[1].fd = wl_display_get_fd(wl_dpy);
    fds[1].events = POLLIN;
    fds[2].fd = -1;
    fds[2].events = 0;

    int child_alive = 1;
    while (wl_running) {
        // Retry any paste bytes the pty could not accept yet
        if (wl_paste_buf_len > 0) wl_paste_flush();

        if (sig_reload_theme) {
            sig_reload_theme = 0;
            load_theme_colors(0);
        } else {
            uint64_t now_us = get_time_us();
            if (now_us - last_theme_check_us >= 500000ULL) {
                last_theme_check_us = now_us;
                check_and_reload_theme();
            }
        }

        if (cursor_blink_enabled && !replay_mode && live_term.cursor_visible) {
            uint64_t now_blink = get_time_us();
            if (now_blink - last_cursor_blink_us >= 500000ULL) {
                last_cursor_blink_us = now_blink;
                cursor_blink_state = !cursor_blink_state;
                // Blinking only changes the single cell under the cursor,
                // so dirty just that row instead of forcing a full-screen
                // redraw (which showed up as periodic jank every 500ms).
                mark_line_dirty(live_term.cursor_y, rows);
            }
        }

        cursor_trail_tick();
        
        // Synthetic key repeat: generate repeat events if compositor isn't sending them
        if (wl_repeat_key && wl_key_repeat_rate > 0) {
            uint64_t now_us = get_time_us();
            if (now_us >= wl_repeat_next_us) {
                // Time for a repeat — generate it
                uint32_t keycode = wl_repeat_key;
                wayland_handle_key(keycode, WL_KEYBOARD_KEY_STATE_PRESSED, 0);
                // Schedule next repeat
                wl_repeat_next_us = now_us + (1000000ULL / wl_key_repeat_rate);
            }
        }
        
        // Pace presentation during bursts; dirty rows accumulate until the
        // next allowed render, so deferring never loses an update.
        if (render_pacing_allows()) {
            render_frame();
            wayland_present();
        }

        int status;
        pid_t wpid = waitpid(child_pid, &status, WNOHANG);
        if (wpid == child_pid || (wpid < 0 && errno != EINTR)) {
            child_alive = 0;
            char buf[16384];
            ssize_t n;
            while ((n = read(pty_master, buf, sizeof(buf))) > 0) {
                for (ssize_t i = 0; i < n; i++)
                    term_put_byte_internal(&live_term, (unsigned char)buf[i], 1);
            }
            render_frame();
            wayland_present();
            break;
        }

        int nfds = 2;
        if (wl_paste_fd >= 0) {
            fds[2].fd = wl_paste_fd;
            fds[2].events = POLLIN;
            nfds = 3;
        } else {
            fds[2].fd = -1;
            fds[2].events = 0;
        }

        int ret = poll(fds, nfds, cursor_trail_frame_active ? 8 : 20);
        if (ret < 0 && errno == EINTR) continue;

        if (fds[0].revents & POLLIN) {
            if (cursor_blink_enabled) {
                cursor_blink_state = 1;
                last_cursor_blink_us = get_time_us();
            }
            // Single read per loop iteration (kitty-style): process one chunk,
            // then fall through to render_frame() + wayland_present() so that
            // intermediate states (progress bars, multi-line updates) are
            // visible. The old while-drain loop processed ALL available data
            // before rendering, so fast output like "aura -Syyu" was only
            // ever seen in its final state.
            // Use a smaller buffer (4KB) to get more frequent renders.
            char buf[FLIGHT_CHUNK_CAP];
            ssize_t n = read(pty_master, buf, sizeof(buf));
            if (n > 0) {
                if (flight_start_us == 0) flight_start_us = get_time_us();
                uint64_t now = get_time_us();
                int f_idx = flight_head;
                flight_log[f_idx].ts_us = now;
                // Chunks are capped at FLIGHT_CHUNK_CAP (the read buffer
                // size), so allocate each ring slot once and reuse it:
                // no malloc/free churn on the hot path during bursts.
                if (!flight_log[f_idx].data) {
                    flight_log[f_idx].data = malloc(FLIGHT_CHUNK_CAP);
                }
                if (flight_log[f_idx].data) {
                    uint32_t cpy = ((uint32_t)n < FLIGHT_CHUNK_CAP) ? (uint32_t)n : FLIGHT_CHUNK_CAP;
                    flight_log[f_idx].len = cpy;
                    memcpy(flight_log[f_idx].data, buf, cpy);
                } else {
                    flight_log[f_idx].len = 0;
                }
                flight_head = (flight_head + 1) % MAX_FLIGHT_CHUNKS;
                if (flight_count < MAX_FLIGHT_CHUNKS) flight_count++;
                flight_total_recorded++;
                for (ssize_t i = 0; i < n; i++)
                    term_put_byte_internal(&live_term, (unsigned char)buf[i], 1);
                if (!replay_mode && scroll_offset > 0) {
                    scroll_offset = 0;
                    dirty_all = 1;
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                           errno != EINTR)) {
                wl_running = 0;
            }
        }

        if (fds[1].revents & POLLIN) {
            while (wl_display_prepare_read(wl_dpy) != 0) {
                wl_display_dispatch_pending(wl_dpy);
            }
            wl_display_flush(wl_dpy);
            if (wl_display_read_events(wl_dpy) == 0) {
                wl_display_dispatch_pending(wl_dpy);
            } else {
                wl_display_cancel_read(wl_dpy);
            }
        }

        if (nfds == 3 && (fds[2].revents & (POLLIN | POLLERR | POLLHUP))) {
            wl_paste_read();
        }
    }
    return child_alive;
}
#endif /* USE_WAYLAND */

int main(int argc, char *argv[]) {
    setlocale(LC_ALL, "");
    init_gamma_lut();
    init_default_keybindings();
    if (getenv("GOATTY_DEBUG_KEYBOARD")) debug_keyboard = 1;
    const char *pace_env = getenv("GOATTY_RENDER_PACING_US");
    if (pace_env && *pace_env) {
        long v = strtol(pace_env, NULL, 10);
        if (v >= 0) render_min_interval_us = (uint64_t)v;
    }
    const char *opt_title = NULL;
    const char *opt_dir = NULL;
    const char *opt_class = NULL;
    char **cmd_argv = NULL;

    load_config();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-e") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: -e requires an argument\n");
                return 1;
            }
            cmd_argv = &argv[i + 1];
            break;
        } else if (strcmp(argv[i], "-T") == 0 || strcmp(argv[i], "-t") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            opt_title = argv[++i];
        } else if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--working-directory") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            opt_dir = argv[++i];
        } else if (strncmp(argv[i], "--working-directory=", 20) == 0) {
            opt_dir = argv[i] + 20;
        } else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--font-size") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            int sz = atoi(argv[++i]);
            if (sz >= 6 && sz <= 72) {
                font_pt = sz;
                default_font_pt = sz;
            }
        } else if (strncmp(argv[i], "--font-size=", 12) == 0) {
            int sz = atoi(argv[i] + 12);
            if (sz >= 6 && sz <= 72) {
                font_pt = sz;
                default_font_pt = sz;
            }
        } else if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--font") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            const char *farg = argv[++i];
            snprintf(config_font_family, sizeof(config_font_family), "%s", farg);
        } else if (strncmp(argv[i], "--font=", 7) == 0) {
            const char *farg = argv[i] + 7;
            snprintf(config_font_family, sizeof(config_font_family), "%s", farg);
        } else if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--class") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            opt_class = argv[++i];
        } else if (strncmp(argv[i], "--class=", 8) == 0) {
            opt_class = argv[i] + 8;
        } else if (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--padding") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "goatty: %s requires an argument\n", argv[i]);
                return 1;
            }
            int p = atoi(argv[++i]);
            if (p >= 0 && p <= 100) { padding = p; padding_x = p; padding_y = p; }
        } else if (strncmp(argv[i], "--padding=", 10) == 0) {
            int p = atoi(argv[i] + 10);
            if (p >= 0 && p <= 100) { padding = p; padding_x = p; padding_y = p; }
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("goatty %s\n", VERSION);
            return 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: goatty [options] [-e <cmd> [args...]]\n\n"
                   "Options:\n"
                   "  -e <cmd> [args...]             Execute command with arguments instead of shell\n"
                   "  -T, -t <title>                 Override initial window title\n"
                   "  -d, --working-directory <dir>  Set starting working directory\n"
                   "  -s, --font-size <pt>           Set font size in points (6..72, default: 12)\n"
                   "  -f, --font <family>            Set font family (e.g. 'JetBrainsMono Nerd Font')\n"
                   "  -c, --class <name>             Set window class and instance name\n"
                   "  -p, --padding <px>             Set internal window padding in pixels (default: 12)\n"
                   "  -v, --version                  Display version information and exit\n"
                   "  -h, --help                     Display this help message and exit\n");
            return 0;
        } else if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                cmd_argv = &argv[i + 1];
            }
            break;
        } else {
            fprintf(stderr, "goatty: invalid option '%s'\n", argv[i]);
            fprintf(stderr, "Try 'goatty --help' for more information.\n");
            return 1;
        }
    }

    if (opt_dir) {
        struct stat st;
        if (stat(opt_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "goatty: cannot access directory '%s': No such directory\n", opt_dir);
            return 1;
        }
    }

    load_theme_colors(1);
    signal(SIGUSR1, handle_sigusr1);

#ifdef USE_WAYLAND
    // Native Wayland when a compositor socket is present; the X11 path stays
    // the default when WAYLAND_DISPLAY is unset.
    use_wayland = (getenv("WAYLAND_DISPLAY") != NULL);
#endif

#ifdef USE_WAYLAND
    if (use_wayland) {
        // Wayland exposes no DPI; assume the X11 default of 96 so the
        // point-based margin/font scaling below matches X11 behaviour.
        display_dpi = 96;
    } else
#endif
    {
        dpy = XOpenDisplay(NULL);
        if (!dpy) {
            fprintf(stderr, "Cannot open X display\n");
            return 1;
        }
        detect_modifier_masks(dpy);
        update_display_dpi(dpy);
    }

    // Default margin matches kitty's window_margin_width (in points, so it
    // scales with the display DPI); a config padding value takes precedence
    if (!padding_user_set) {
        int p = (int)(DEFAULT_MARGIN_PT * display_dpi / 72.0 + 0.5);
        padding = padding_x = padding_y = p;
    }

    if (FT_Init_FreeType(&ft_lib)) {
        fprintf(stderr, "Failed to initialize FreeType\n");
        XCloseDisplay(dpy);
        return 1;
    }

    if (!FcInit()) {
        fprintf(stderr, "Failed to initialize Fontconfig\n");
        FT_Done_FreeType(ft_lib);
        XCloseDisplay(dpy);
        return 1;
    }
    fc_inited = 1;

    int face_idx = 0;
    char *font_file = NULL;
    ft_face = NULL;

    // 0. Check custom font family if configured
    if (config_font_family[0]) {
        font_file = resolve_font_path(config_font_family, 1, &face_idx);
        if (font_file && FT_New_Face(ft_lib, font_file, face_idx, &ft_face) == 0) {
            if (!face_has_basic_latin(ft_face)) {
                fprintf(stderr, "goatty: warning: requested font '%s' lacks basic Latin glyphs, falling back\n",
                        config_font_family);
                FT_Done_Face(ft_face);
                ft_face = NULL;
            }
        }
        if (!ft_face) {
            if (font_file) { free(font_file); font_file = NULL; }
            fprintf(stderr, "goatty: warning: could not load requested font '%s', falling back to defaults\n", config_font_family);
        }
    }

    if (!ft_face) {
        // 1. Cascade through system Fontconfig monospace patterns and aliases.
        // Non-Mono Nerd Font first: the Mono variant edits wide Nerd-Font
        // symbols down to monospace width (a 14px icon becomes 9px), which
        // reads as shrunken glyphs. kitty uses the non-Mono family.
        const char *fc_cascade[] = {
            "JetBrainsMono Nerd Font",
            "JetBrainsMono Nerd Font Mono",
            "monospace",
            "ui-monospace",
            "fixed",
            "terminal",
            ":spacing=mono",
            NULL
        };
        for (int i = 0; fc_cascade[i]; i++) {
            font_file = resolve_font_path(fc_cascade[i], 0, &face_idx);
            if (font_file) {
                if (FT_New_Face(ft_lib, font_file, face_idx, &ft_face) == 0) {
                    if (face_has_basic_latin(ft_face)) break;
                    FT_Done_Face(ft_face);
                    ft_face = NULL;
                }
                free(font_file);
                font_file = NULL;
            }
        }
    }

    if (!ft_face) {
        // 2. Check bundled JetBrainsMono Nerd Font relative to executable, DATADIR, or cwd
        char exe_buf[1024];
        ssize_t elen = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
        if (elen > 0) {
            exe_buf[elen] = '\0';
            char *slash = strrchr(exe_buf, '/');
            if (slash) {
                *slash = '\0';
                char fpath[1024];
                if (snprintf(fpath, sizeof(fpath), "%s/fonts/JetBrainsMonoNerdFont-Regular.ttf", exe_buf) < (int)sizeof(fpath) && access(fpath, R_OK) == 0) {
                    font_file = strdup(fpath);
                } else if (snprintf(fpath, sizeof(fpath), "%s/../share/goatty/fonts/JetBrainsMonoNerdFont-Regular.ttf", exe_buf) < (int)sizeof(fpath) && access(fpath, R_OK) == 0) {
                    font_file = strdup(fpath);
                }
            }
        }
        if (!font_file) {
            const char *sys_paths[] = {
#ifdef DATADIR
                DATADIR "/goatty/fonts/JetBrainsMonoNerdFont-Regular.ttf",
#endif
                "/usr/local/share/goatty/fonts/JetBrainsMonoNerdFont-Regular.ttf",
                "/usr/share/goatty/fonts/JetBrainsMonoNerdFont-Regular.ttf",
                "fonts/JetBrainsMonoNerdFont-Regular.ttf",
                "./fonts/JetBrainsMonoNerdFont-Regular.ttf",
                NULL
            };
            for (int i = 0; sys_paths[i]; i++) {
                if (access(sys_paths[i], R_OK) == 0) {
                    font_file = strdup(sys_paths[i]);
                    break;
                }
            }
        }
        if (font_file) {
            if (FT_New_Face(ft_lib, font_file, face_idx, &ft_face) != 0) {
                free(font_file);
                font_file = NULL;
            }
        }
    }

    if (!ft_face) {
        // 3. Fall back to remaining Fontconfig lookups
        const char *fallback_names[] = {
            "JetBrainsMono Nerd Font",
            "JetBrainsMono Nerd Font",
            "Nerd Font",
            NULL
        };
        for (int i = 0; fallback_names[i]; i++) {
            font_file = resolve_font_path(fallback_names[i], 0, &face_idx);
            if (font_file) {
                if (FT_New_Face(ft_lib, font_file, face_idx, &ft_face) == 0) {
                    if (face_has_basic_latin(ft_face)) break;
                    FT_Done_Face(ft_face);
                    ft_face = NULL;
                }
                free(font_file);
                font_file = NULL;
            }
        }
        if (!ft_face) {
            fprintf(stderr, "goatty: could not load system monospace or fallback fonts\n");
            if (font_file) free(font_file);
            FcFini();
            FT_Done_FreeType(ft_lib);
            XCloseDisplay(dpy);
            return 1;
        }
    }
    if (font_file) free(font_file);

    set_face_font_size(ft_face, font_pt);
    FT_Load_Char(ft_face, 'M', term_load_flags());

    // Load Bold face for SGR-1 rendering (non-fatal if unavailable)
    {
        char bold_path[1024];
        // Try bundled Bold relative to executable
        char exe_buf[1024];
        ssize_t elen = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
        if (elen > 0) {
            exe_buf[elen] = '\0';
            char *slash = strrchr(exe_buf, '/');
            if (slash) {
                *slash = '\0';
                if (snprintf(bold_path, sizeof(bold_path), "%s/fonts/JetBrainsMonoNerdFont-Bold.ttf", exe_buf) < (int)sizeof(bold_path) && access(bold_path, R_OK) == 0) {
                    if (FT_New_Face(ft_lib, bold_path, 0, &ft_face_bold) == 0) {
                        set_face_font_size(ft_face_bold, font_pt);
                        FT_Load_Char(ft_face_bold, 'M', term_load_flags());
                    }
                }
            }
        }
        // Try system paths
        if (!ft_face_bold) {
            const char *bold_sys[] = {
#ifdef DATADIR
                DATADIR "/goatty/fonts/JetBrainsMonoNerdFont-Bold.ttf",
#endif
                "/usr/local/share/goatty/fonts/JetBrainsMonoNerdFont-Bold.ttf",
                "/usr/share/goatty/fonts/JetBrainsMonoNerdFont-Bold.ttf",
                "fonts/JetBrainsMonoNerdFont-Bold.ttf",
                "./fonts/JetBrainsMonoNerdFont-Bold.ttf",
                NULL
            };
            for (int i = 0; bold_sys[i]; i++) {
                if (access(bold_sys[i], R_OK) == 0) {
                    if (FT_New_Face(ft_lib, bold_sys[i], 0, &ft_face_bold) == 0) {
                        set_face_font_size(ft_face_bold, font_pt);
                        FT_Load_Char(ft_face_bold, 'M', term_load_flags());
                        break;
                    }
                }
            }
        }
    }

    // HarfBuzz shaping face for ligatures (non-fatal if unavailable)
    hb_font = hb_ft_font_create(ft_face, NULL);
    if (hb_font) hb_ft_font_set_load_flags(hb_font, term_load_flags());

    compute_cell_metrics(ft_face, &char_w, &char_h);
    ascender_px = ft_face->size->metrics.ascender >> 6;

    win_w = cols * char_w + padding_x * 2;
    win_h = rows * char_h + padding_y * 2;
    term_init(&live_term, cols, rows);
    term_init(&replay_term, cols, rows);
    if (!live_term.primary_grid || !replay_term.primary_grid) {
        fprintf(stderr, "goatty: failed to allocate terminal grid buffers\n");
        cleanup_resources(0);
        return 1;
    }

    dirty = calloc(rows, sizeof(uint8_t));
    if (!dirty) {
        fprintf(stderr, "goatty: failed to allocate dirty buffer\n");
        cleanup_resources(0);
        return 1;
    }
    dirty_cap = rows;
    memset(dirty, 1, rows * sizeof(uint8_t));

    rendered_rows = calloc(rows, sizeof(uint8_t));
    if (!rendered_rows) {
        fprintf(stderr, "goatty: failed to allocate rendered-rows buffer\n");
        cleanup_resources(0);
        return 1;
    }
    rendered_rows_cap = rows;

    struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols, .ws_xpixel = (unsigned short)win_w, .ws_ypixel = (unsigned short)win_h };
    pid_t pid = forkpty(&pty_master, NULL, NULL, &ws);
    if (pid < 0) {
        perror("forkpty");
        cleanup_resources(0);
        return 1;
    }
    if (pid == 0) {
        if (pty_master > 2) close(pty_master);
        if (opt_dir) {
            if (chdir(opt_dir) != 0) {
                perror("goatty: chdir");
            }
        }
        configure_child_env();
        if (cmd_argv) {
            execvp(cmd_argv[0], cmd_argv);
            perror("execvp");
            _exit(127);
        }
        const char *shell = getenv("SHELL");
        if (!shell || !*shell) {
            struct passwd *pw = getpwuid(getuid());
            if (pw && pw->pw_shell && *pw->pw_shell) {
                shell = pw->pw_shell;
            } else {
                shell = "/bin/sh";
            }
        }

        execl(shell, shell, (char *)NULL);
        _exit(1);
    }

    int flags = fcntl(pty_master, F_GETFL, 0);
    fcntl(pty_master, F_SETFL, flags | O_NONBLOCK);

#ifdef USE_WAYLAND
    if (use_wayland) {
        wayland_init(opt_title);
        if (!wl_dpy || !wl_surf) {
            cleanup_resources(pid);
            return 1;
        }
        int child_alive = wayland_run(pid);
        cleanup_resources(child_alive ? pid : 0);
        return 0;
    }
#endif

    int screen = DefaultScreen(dpy);
    vis = DefaultVisual(dpy, screen);
    depth = DefaultDepth(dpy, screen);
    Window root = RootWindow(dpy, screen);
    win = XCreateSimpleWindow(dpy, root, 100, 100, win_w, win_h, 0, 0, COLOR_BG);
    gc = XCreateGC(dpy, win, 0, NULL);

    if (init_framebuffer(win_w, win_h) != 0) {
        fprintf(stderr, "Failed to initialize framebuffer\n");
        cleanup_resources(pid);
        return 1;
    }

    XSelectInput(dpy, win, ExposureMask | FocusChangeMask | KeyPressMask | KeyReleaseMask |
                           StructureNotifyMask | ButtonPressMask | ButtonReleaseMask |
                           ButtonMotionMask);
    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);

    atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    atom_targets = XInternAtom(dpy, "TARGETS", False);
    atom_sel_data = XInternAtom(dpy, "GOATTY_SELECTION", False);
    atom_net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    atom_net_wm_icon_name = XInternAtom(dpy, "_NET_WM_ICON_NAME", False);
    atom_net_wm_icon = XInternAtom(dpy, "_NET_WM_ICON", False);
    atom_net_wm_pid = XInternAtom(dpy, "_NET_WM_PID", False);

    XClassHint class_hint;
    class_hint.res_name = (char *) (opt_class ? opt_class : "goatty");
    class_hint.res_class = (char *) (opt_class ? opt_class : "Goatty");
    XSetClassHint(dpy, win, &class_hint);

    update_wm_normal_hints();

    long pid_val = (long)getpid();
    XChangeProperty(dpy, win, atom_net_wm_pid, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&pid_val, 1);

    // Window transparency for wallpaper bleed under compositors (Hyprland, picom)
    if (window_opacity > 0.0 && window_opacity < 1.0) {
        Atom atom_opacity = XInternAtom(dpy, "_NET_WM_WINDOW_OPACITY", False);
        uint32_t opac = (uint32_t)(window_opacity * 4294967295.0 + 0.5);
        XChangeProperty(dpy, win, atom_opacity, XA_CARDINAL, 32, PropModeReplace,
                        (unsigned char *)&opac, 1);
    }

    set_window_title(opt_title ? opt_title : "Goatty");
    setup_window_icon(dpy, win);
    XMapWindow(dpy, win);

    struct pollfd fds[2];
    fds[0].fd = pty_master;
    fds[0].events = POLLIN;
    fds[1].fd = ConnectionNumber(dpy);
    fds[1].events = POLLIN;

    int running = 1;
    int child_alive = 1;

    while (running) {
        if (sig_reload_theme) {
            sig_reload_theme = 0;
            load_theme_colors(0);
        } else {
            uint64_t now_us = get_time_us();
            if (now_us - last_theme_check_us >= 500000ULL) {
                last_theme_check_us = now_us;
                check_and_reload_theme();
            }
        }

        if (cursor_blink_enabled && !replay_mode && live_term.cursor_visible) {
            uint64_t now_blink = get_time_us();
            if (now_blink - last_cursor_blink_us >= 500000ULL) {
                last_cursor_blink_us = now_blink;
                cursor_blink_state = !cursor_blink_state;
                // Blinking only changes the single cell under the cursor,
                // so dirty just that row instead of forcing a full-screen
                // redraw (which showed up as periodic jank every 500ms).
                mark_line_dirty(live_term.cursor_y, rows);
            }
        }

        cursor_trail_tick();
        // Pace presentation during bursts; dirty rows accumulate until the
        // next allowed render, so deferring never loses an update.
        if (render_pacing_allows()) render_frame();

        int status;
        pid_t wpid = waitpid(pid, &status, WNOHANG);
        if (wpid == pid || (wpid < 0 && errno != EINTR)) {
            child_alive = 0;
            char buf[16384];
            ssize_t n;
            while ((n = read(pty_master, buf, sizeof(buf))) > 0) {
                for (ssize_t i = 0; i < n; i++) {
                    term_put_byte_internal(&live_term, (unsigned char)buf[i], 1);
                }
            }
            render_frame();
            break;
        }

        int ret = poll(fds, 2, cursor_trail_frame_active ? 8 : 20);
        if (ret < 0 && errno == EINTR) continue;

        if (fds[0].revents & POLLIN) {
            if (cursor_blink_enabled) {
                cursor_blink_state = 1;
                last_cursor_blink_us = get_time_us();
            }
            // Single read per loop iteration (kitty-style, same fix as the
            // Wayland loop): process one chunk, then fall through to
            // render_frame() so intermediate states (progress bars,
            // multi-line updates) are visible. The old while-drain loop
            // processed ALL available data before rendering, so fast output
            // like "aura -Syyu" was only ever seen in its final state.
            // Use a smaller buffer (4KB) to get more frequent renders.
            char buf[FLIGHT_CHUNK_CAP];
            ssize_t n = read(pty_master, buf, sizeof(buf));
            if (n > 0) {
                // Record into Flight Log
                if (flight_start_us == 0) flight_start_us = get_time_us();
                uint64_t now = get_time_us();

                int f_idx = flight_head;
                flight_log[f_idx].ts_us = now;
                // Chunks are capped at FLIGHT_CHUNK_CAP (the read buffer
                // size), so allocate each ring slot once and reuse it:
                // no malloc/free churn on the hot path during bursts.
                if (!flight_log[f_idx].data) {
                    flight_log[f_idx].data = malloc(FLIGHT_CHUNK_CAP);
                }
                if (flight_log[f_idx].data) {
                    uint32_t cpy = ((uint32_t)n < FLIGHT_CHUNK_CAP) ? (uint32_t)n : FLIGHT_CHUNK_CAP;
                    flight_log[f_idx].len = cpy;
                    memcpy(flight_log[f_idx].data, buf, cpy);
                } else {
                    flight_log[f_idx].len = 0;
                }

                flight_head = (flight_head + 1) % MAX_FLIGHT_CHUNKS;
                if (flight_count < MAX_FLIGHT_CHUNKS) flight_count++;
                flight_total_recorded++;

                // Parse into Live Terminal
                for (ssize_t i = 0; i < n; i++) {
                    term_put_byte_internal(&live_term, (unsigned char)buf[i], 1);
                }

                if (!replay_mode && scroll_offset > 0) {
                    scroll_offset = 0;
                    dirty_all = 1;
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                           errno != EINTR)) {
                running = 0;
            }
        }

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress) {
                int action = KBD_ACT_PRESS;
                if (kbd_find_pressed(ev.xkey.keycode) >= 0) action = KBD_ACT_REPEAT;
                kbd_mark_pressed(ev.xkey.keycode, 1);
                handle_key_press_event(&ev.xkey, action);
            } else if (ev.type == KeyRelease) {
                if (kbd_find_pressed(ev.xkey.keycode) >= 0) {
                    kbd_mark_pressed(ev.xkey.keycode, 0);
                    handle_key_release_event(&ev.xkey);
                }
            } else if (ev.type == FocusIn) {
                last_focus_us = get_time_us();
                if (focus_tracking && pty_master >= 0 && !replay_mode)
                    pty_write(pty_master, "\x1b[I", 3);
            } else if (ev.type == FocusOut) {
                if (focus_tracking && pty_master >= 0 && !replay_mode)
                    pty_write(pty_master, "\x1b[O", 3);
            } else if (ev.type == ButtonPress) {
                if (replay_mode) continue;
                int c = (ev.xbutton.x - padding_x) / char_w;
                int r = (ev.xbutton.y - padding_y) / char_h;
                if (c < 0) c = 0;
                if (c >= cols) c = cols - 1;
                if (r < 0) r = 0;
                if (r >= rows) r = rows - 1;

                if (mouse_mode != MOUSE_MODE_OFF && !(ev.xbutton.state & ShiftMask)) {
                    int btn = -1;
                    if (ev.xbutton.button == Button1) btn = 0;
                    else if (ev.xbutton.button == Button2) btn = 1;
                    else if (ev.xbutton.button == Button3) btn = 2;
                    else if (ev.xbutton.button == Button4) btn = 64;
                    else if (ev.xbutton.button == Button5) btn = 65;

                    if (btn >= 0) send_mouse_event(btn, c, r, ev.xbutton.state, 0);
                    continue;
                }

                if (ev.xbutton.button == Button1) {
                    Time click_time = ev.xbutton.time;
                    if (click_time - last_click_time < 350 && abs(c - last_click_c) <= 1 && r == last_click_r) {
                        click_count++;
                    } else {
                        click_count = 1;
                    }
                    last_click_time = click_time;
                    last_click_c = c;
                    last_click_r = r;

                    if (click_count == 2) {
                        select_word_at(r, c);
                    } else if (click_count >= 3) {
                        select_line_at(r);
                    } else {
                        // kitty's mousemap: an existing (non-empty) selection
                        // aborts the click's prompt action; otherwise move the
                        // shell cursor to the click when at a prompt
                        int had_selection = sel_active &&
                                          (sel_start_r != sel_end_r || sel_start_c != sel_end_c);
                        sel_active = 1;
                        sel_start_c = sel_end_c = c;
                        sel_start_r = sel_end_r = r;
                        dirty_all = 1;
                        if (!had_selection) move_cursor_to_click(c, r);
                    }
                } else if (ev.xbutton.button == Button2) {
                    clipboard_fetch_mode = CLIPBOARD_FETCH_PASTE;
                    XConvertSelection(dpy, XA_PRIMARY, atom_utf8, atom_sel_data, win, CurrentTime);
                } else if (ev.xbutton.button == Button4) {
                    if (live_term.is_alt_screen) {
                        // Alt-screen without tracking: opt-in arrow synthesis
                        if (alt_screen_wheel_arrows) pty_write(pty_master, "\x1b[A", 3);
                    } else {
                        scroll_offset += 3;
                        if (scroll_offset > hist_count) scroll_offset = hist_count;
                        dirty_all = 1;
                    }
                } else if (ev.xbutton.button == Button5) {
                    if (live_term.is_alt_screen) {
                        if (alt_screen_wheel_arrows) pty_write(pty_master, "\x1b[B", 3);
                    } else {
                        scroll_offset -= 3;
                        if (scroll_offset < 0) scroll_offset = 0;
                        dirty_all = 1;
                    }
                }
            } else if (ev.type == MotionNotify && !replay_mode) {
                int c = (ev.xmotion.x - padding_x) / char_w;
                int r = (ev.xmotion.y - padding_y) / char_h;
                if (c < 0) c = 0;
                if (c >= cols) c = cols - 1;
                if (r < 0) r = 0;
                if (r >= rows) r = rows - 1;

                if (mouse_mode != MOUSE_MODE_OFF && !(ev.xmotion.state & ShiftMask)) {
                    if (mouse_mode == MOUSE_MODE_BUTTON_EVENT && !(ev.xmotion.state & (Button1Mask | Button2Mask | Button3Mask))) {
                        continue;
                    }
                    int btn = 32;
                    if (ev.xmotion.state & Button1Mask) btn += 0;
                    else if (ev.xmotion.state & Button2Mask) btn += 1;
                    else if (ev.xmotion.state & Button3Mask) btn += 2;
                    else btn += 3;

                    if (ev.xmotion.state & ShiftMask) btn |= 4;
                    if (ev.xmotion.state & Mod1Mask) btn |= 8;
                    if (ev.xmotion.state & ControlMask) btn |= 16;

                    char mbuf[32];
                    int mlen;
                    if (mouse_sgr) {
                        mlen = snprintf(mbuf, sizeof(mbuf), "\x1b[<%d;%d;%dM", btn, c + 1, r + 1);
                    } else {
                        mlen = snprintf(mbuf, sizeof(mbuf), "\x1b[M%c%c%c", 32 + btn, 33 + c, 33 + r);
                    }
                    if (mlen > 0) pty_write(pty_master, mbuf, (size_t)mlen);
                    continue;
                }

                if (sel_active) {
                    if (c != sel_end_c || r != sel_end_r) {
                        sel_end_c = c;
                        sel_end_r = r;
                        dirty_all = 1;
                    }
                }
            } else if (ev.type == ButtonRelease && !replay_mode) {
                int c = (ev.xbutton.x - padding_x) / char_w;
                int r = (ev.xbutton.y - padding_y) / char_h;
                if (c < 0) c = 0;
                if (c >= cols) c = cols - 1;
                if (r < 0) r = 0;
                if (r >= rows) r = rows - 1;

                if (mouse_mode != MOUSE_MODE_OFF && !(ev.xbutton.state & ShiftMask)) {
                    int btn = -1;
                    if (ev.xbutton.button == Button1) btn = 0;
                    else if (ev.xbutton.button == Button2) btn = 1;
                    else if (ev.xbutton.button == Button3) btn = 2;

                    if (btn >= 0) send_mouse_event(btn, c, r, ev.xbutton.state, 1);
                    continue;
                }

                if (ev.xbutton.button == Button1 && sel_active) {
                    sel_active = 0;
                    sel_end_c = c;
                    sel_end_r = r;
                    if (sel_start_c == sel_end_c && sel_start_r == sel_end_r) {
                        sel_start_r = sel_start_c = sel_end_r = sel_end_c = -1;
                    } else {
                        copy_selection_text();
                    }
                    dirty_all = 1;
                }
            } else if (ev.type == SelectionRequest) {
                XSelectionRequestEvent *req = &ev.xselectionrequest;
                XSelectionEvent se;
                se.type = SelectionNotify;
                se.requestor = req->requestor;
                se.selection = req->selection;
                se.target = req->target;
                se.time = req->time;
                se.property = None;

                if (req->target == atom_targets) {
                    Atom targets[] = { atom_utf8, XA_STRING };
                    XChangeProperty(dpy, req->requestor, req->property, XA_ATOM, 32,
                                    PropModeReplace, (unsigned char *)targets, 2);
                    se.property = req->property;
                } else if (req->target == atom_utf8 || req->target == XA_STRING) {
                    if (sel_text) {
                        XChangeProperty(dpy, req->requestor, req->property, req->target, 8,
                                        PropModeReplace, (unsigned char *)sel_text, strlen(sel_text));
                        se.property = req->property;
                    }
                }
                XSendEvent(dpy, req->requestor, False, 0, (XEvent *)&se);
            } else if (ev.type == SelectionNotify) {
                if (clipboard_fetch_mode == CLIPBOARD_FETCH_QUERY) {
                    clipboard_fetch_mode = CLIPBOARD_FETCH_NONE;
                    char *encoded = NULL;
                    int elen = 0;
                    if (ev.xselection.property != None) {
                        Atom type;
                        int format;
                        unsigned long nitems, bytes_after;
                        unsigned char *prop = NULL;
                        if (XGetWindowProperty(dpy, win, ev.xselection.property, 0, 65536, True,
                                               AnyPropertyType, &type, &format, &nitems, &bytes_after, &prop) == Success) {
                            if (prop && nitems > 0) {
                                size_t enc_max = ((size_t)nitems + 2) / 3 * 4 + 8;
                                encoded = malloc(enc_max);
                                if (encoded) elen = b64_encode((char *)prop, nitems, encoded, enc_max);
                            }
                            if (prop) XFree(prop);
                        }
                    }
                    if (pty_master >= 0) {
                        if (encoded && elen > 0) {
                            size_t rmax = (size_t)elen + 16;
                            char *resp = malloc(rmax);
                            if (resp) {
                                int rlen = snprintf(resp, rmax, "\x1b]52;%c;%s\x1b\\",
                                                    osc52_query_where, encoded);
                                if (rlen > 0) pty_write(pty_master, resp, (size_t)rlen);
                                free(resp);
                            }
                        } else {
                            char empty[16];
                            int el = snprintf(empty, sizeof(empty), "\x1b]52;%c;\x1b\\", osc52_query_where);
                            if (el > 0) pty_write(pty_master, empty, (size_t)el);
                        }
                    }
                    free(encoded);
                } else if (ev.xselection.property != None) {
                    Atom type;
                    int format;
                    unsigned long nitems, bytes_after;
                    unsigned char *prop = NULL;
                    if (XGetWindowProperty(dpy, win, ev.xselection.property, 0, 65536, True,
                                           AnyPropertyType, &type, &format, &nitems, &bytes_after, &prop) == Success) {
                        if (prop && nitems > 0) {
                            if (bracketed_paste) pty_write(pty_master, "\x1b[200~", 6);
                            pty_write(pty_master, prop, nitems);
                            if (bracketed_paste) pty_write(pty_master, "\x1b[201~", 6);
                        }
                        if (prop) XFree(prop);
                    }
                }
            } else if (ev.type == ConfigureNotify) {
                resize_terminal(ev.xconfigure.width, ev.xconfigure.height);
            } else if (ev.type == Expose) {
                dirty_all = 1;
            } else if (ev.type == ClientMessage) {
                if ((Atom)ev.xclient.data.l[0] == wm_delete) {
                    running = 0;
                }
            }
        }
    }

    cleanup_resources(child_alive ? pid : 0);
    return 0;
}
