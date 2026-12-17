# Included by tools/perf/pgo-build.sh (make -f Makefile -f tools/perf/pgo-noprofile.mk)
# for the profile-use build only.
#
# The test-based training never draws a frame, so every function in the
# rendering/UI-backend files has a zero count in the profile. Clang treats
# zero-count code as cold: it optimizes it for size and inlines less, which can
# make drawing slower than in a normal build. These files are compiled without
# the profile instead (normal -O2/-Os heuristics; they still take part in LTO).
# --train play, which does draw frames, sets PGO_NO_PROFILE_SRCS to empty.
#
# Works with GNU make 3.81 (macOS) and newer.

PGO_NO_PROFILE_SRCS ?= sdltiles cata_tiles cata_shader shader_tint_self_test \
  sdl_font sdl_geometry sdl_quad_batch sdl_utils sdl_wrappers sdl_gamepad \
  sdlsound sound_backend_sdl3 font_loader tileset_loader mod_tileset \
  cata_imgui dialogue_imgui imgui_demo
# Flags removed from those files (patterns for $(filter-out)).
PGO_PROFILE_FLAGS ?= -fprofile-instr-use=% -fprofile-use -fprofile-use=% -fprofile-partial-training

# Target-specific := expands now, i.e. from the final global CXXFLAGS. The PCH
# was built with the profile flags, so these files skip it.
define pgo_no_profile_rule
$(ODIR)/$(1).o: CXXFLAGS := $(filter-out $(PGO_PROFILE_FLAGS),$(CXXFLAGS))
$(ODIR)/$(1).o: PCHFLAGS :=
endef
$(foreach f,$(PGO_NO_PROFILE_SRCS),$(eval $(call pgo_no_profile_rule,$(f))))
