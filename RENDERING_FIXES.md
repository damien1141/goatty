# Goatty Rendering Fixes

## Summary

Fixed multiple rendering issues in goatty's Wayland backend to match kitty's behavior for fast/bursty output.

## Fixes Applied

### 1. Burst Rendering (Single Read Per Iteration)
**Problem**: The old `while ((n = read(...)) > 0)` drain loop processed ALL available PTY data before rendering. Fast output like `aura -Syyu` was fully processed in one shot, so only the final state was ever rendered.

**Fix** (main.c:6024-6062):
- Changed to a **single `read()` per loop iteration** (kitty-style)
- Reduced buffer size from 16KB to 4KB for more frequent renders
- Now: read one chunk → process → `render_frame()` → `wayland_present()` → poll again → next chunk
- Intermediate states (progress bars, multi-line updates) are now visible

**Rationale**: Kitty uses a separate I/O thread that reads PTY data and wakes the main loop only when enough data has accumulated (64KB or 250µs). Goatty is single-threaded, so we decouple I/O from rendering within the same thread by processing one chunk per iteration.

### 2. Damage-Band Accumulation
**Problem**: `wl_dirty_y0/y1` was overwritten on each `render_frame()` call. If rendering happened multiple times before `wayland_present()` flushed (which happens more often now due to fix #1), earlier dirty bands were lost.

**Fix** (main.c:3550-3560):
- Union the new dirty band with any pending band before presenting
- Prevents lost updates when rendering outpaces presentation

### 3. Bold Text Rendering
**Problem**: `FLAG_BOLD` (SGR-1) was tracked but never used by the renderer. Bold text looked identical to normal text.

**Fix**:
- Copied `JetBrainsMonoNerdFont-Bold.ttf` to `fonts/` (2.5M)
- Added `ft_face_bold` global + loaded Bold face at startup (main.c:6363-6405)
- Modified `get_glyph(cp, bold)` to use Bold face when `FLAG_BOLD` set (main.c:1200-1213)
- Updated render loop to pass `cell.flags & FLAG_BOLD` to `get_glyph` (main.c:3427-3428)
- Updated glyph cache hash to include bold flag (different cache entries for bold vs normal)
- Added cleanup in `cleanup_resources()` (main.c:5229)

### 4. Mouse Wheel in Alt-Screen
**Problem**: Mouse wheel sent 3× arrow keys (Page Up/Down), which was too fast.

**Fix** (from earlier turn):
- Changed to single Up/Down arrow (1-line scroll)

> **Update**: This synthesis is now opt-in via `alt_screen_wheel_arrows`
> (default off — wheel is inert in alt-screen apps without mouse tracking,
> matching kitty/alacritty/st); the arrows were hijacking scrolling in TUIs
> where Up/Down means "move cursor". Also fixed: the Wayland axis path never
> forwarded wheels to apps WITH mouse tracking enabled (wl_ptr_axis ignored
> mouse_mode entirely), and legacy non-SGR modes silently dropped wheel
> events. Both backends now share one `send_mouse_event()` encoder; covered by
> unit tests in test_terminal.c.

### 5. Key Repeat
**Problem**: Key repeat didn't work properly.

**Fix** (from earlier turn):
- Handle `WL_KEYBOARD_KEY_STATE_REPEATED` + synthetic repeat timer (kitty-style)

## Testing

Run the test script to verify burst rendering:
```bash
cd ~/Documents/Code/dwmterm
./goatty -e /tmp/test_burst_render.sh
```

You should see:
- Progress bars updating progressively (not jumping to 100%)
- Each package's progress visible before moving to the next
- Smooth scrolling instead of freezing
- Bold text rendered in JetBrainsMono Bold

## Architecture Notes

### Kitty's Approach
Kitty uses a **two-thread architecture**:
- **I/O thread**: Reads PTY data into a parser buffer, wakes main loop when ≥64KB or ≥250µs
- **Main thread**: Parses + renders at the display refresh rate (60Hz)

This decouples I/O from rendering, allowing smooth progression even with bursty output.

### Goatty's Approach
Goatty is **single-threaded**, so we decouple I/O from rendering within the same thread:
- Read one chunk per loop iteration
- Render + present between chunks
- Use damage-band accumulation to prevent lost updates

This is less smooth than kitty's two-thread approach, but it's the best we can do without adding threading complexity.

## Known Limitations

1. **Very fast output**: If the child process outputs >4KB in <1ms, some intermediate states may still be missed. This is inherent to the PTY buffering + single-threaded architecture.

2. **No separate I/O thread**: Adding a separate I/O thread (like kitty) would improve smoothness but adds complexity (thread synchronization, buffer management).

## Build & Test

```bash
cd ~/Documents/Code/dwmterm
make              # Build
make test         # Run 62 tests
make test-sanitize # Run with ASan
sudo make install # Install system-wide
```

## Files Changed

- `main.c`: All rendering fixes
- `fonts/JetBrainsMonoNerdFont-Bold.ttf`: New (copied from system)
- `TODO.md`: Updated with fix status

## Credits

Burst rendering approach inspired by kitty's I/O thread + main loop architecture.