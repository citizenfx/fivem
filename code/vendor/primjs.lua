-- PrimJS (lynx-family/primjs) — QuickJS fork with GC, the engine behind
-- ghost-scripting-primjs. The static lib is prebuilt from source with clang-cl
-- (MSVC ABI): the core uses computed-goto dispatch + GNU builtins that cl.exe
-- can't compile, so MSBuild links the prebuilt lib rather than compiling it.
-- See vendor/primjs/ for the vendored headers + lib, and
-- docs: build recipe in tools/build/primjs/ (clang-cl + vcvars).
--
-- ABI-critical defines (DISABLE_NANBOX decides the LEPUSValue layout) MUST match
-- how primjs.lib was built, or every struct passed across the boundary is garbage.

return {
	include = function()
		-- Match the include roots primjs itself builds with so our source's
		-- `#include "quickjs/include/quickjs.h"` and the transitive gc/ basic/
		-- headers all resolve.
		includedirs { '../vendor/primjs' }
		includedirs { '../vendor/primjs/src' }
		includedirs { '../vendor/primjs/src/interpreter' }
		includedirs { '../vendor/primjs/include' }

		defines {
			'DISABLE_NANBOX=0',
			'LYNX_SIMPLIFY=1',
			'OS_WIN=1',
			-- WIN32 pins JS_LIMB_BITS=32 in bignum.h; MUST match how primjs.lib
			-- was built, or js_bigint_* limb-width signatures mismatch at link.
			'WIN32=1',
			'NOMINMAX',
			'WIN32_LEAN_AND_MEAN',
			'PRIMJS_MIN_LOG_LEVEL=5',
		}

		libdirs { '../vendor/primjs/lib/' }
		if os.istarget('windows') then
			-- '.lib' suffix so premake emits it as an external lib (found via
			-- libdirs), not as a project reference to the same-named Utility project.
			links { 'primjs.lib' }
		end
	end,

	run = function()
		-- Prebuilt, local lib — nothing to compile or download here. A dummy
		-- Utility project exists only so `vendor:primjs` is a valid dep target.
		kind 'Utility'
		files { '../vendor/primjs/tag.txt' }
	end
}
