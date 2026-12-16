# goatty: rendering rebuild + wheel fixes + a1 compatibility

- [x] Cursor blink no longer forces full-screen redraw every 500ms (both loops)
- [x] Render pacing during PTY bursts (4ms window; GOATTY_RENDER_PACING_US override)
- [x] Glyph cache LRU eviction; bold/normal cross-hit fix
- [x] Flight recorder preallocated buffers
- [x] Wheel-in-TUI fixes (Wayland axis forwarding, shared encoder, opt-in arrows)
- [x] **Wayland present path rebuilt on foot's reference model** (foot source at
      ~/Documents/Code/foot): per-row damage recorded AT DRAW TIME in a
      rendered_rows bitmap (cannot diverge from what pixels[] holds); same-slot
      commit copies+damages exactly those rows; rotation / dirty-all / reflow /
      fresh-alloc → full-frame copy + full-height damage (foot's age rule).
      Removed the old min/max band accumulation that could publish bands
      excluding drawn rows. Verified: grid-probe under sustained load shows all
      rows live on Wayland (was: top ~25 rows dead); 86/86 tests plain+ASan.
- [x] **Cursor-trail afterimages**: ghost cleanup range was overwritten each
      frame with the quad's CURRENT extent — but corners converge as they chase,
      so early wide frames swept blends onto rows later narrower frames never
      re-marked; settle-cleanup missed them (diagonal streaks after long jumps).
      Fix: monotonic UNION of every row swept by a quad per episode. A/B vs
      forced-buggy build under streaming load: bug shows streak rows along the
      jump path, fixed is clean; user screenshots confirm.
- [x] a1/xui compatibility: DECRQM responder (sync-output detection → atomic
      frames), kitty-keyboard protocol confirmed via caprobe E2E, focus tracking
      1004 on both backends, XTVERSION probe no longer clobbers cursor style
- [x] Verify: build clean; 86/86 tests plain + ASan; lifecycle smoke both
      backends; wheel E2E exact; grim screenshot A/B for rendering + trails
- [ ] Known gap: kitty graphics protocol unimplemented (xui falls back to
      half-block cells); implement if a1 image support is wanted