-- GhostMP PrimJS scripting runtime. Links the prebuilt PrimJS static lib
-- (vendor:primjs) which carries the include roots + ABI defines. The component's
-- own source (PrimJSScriptRuntime.cpp / Component.cpp) is plain C++ calling the
-- LEPUS_* API, compiled with the standard component toolchain.
return function()
	add_dependencies { 'vendor:primjs' }
end
