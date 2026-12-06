-- GhostMP client-side JS scripting runtime.
--
-- Same LEPUS/PrimJS runtime as the server component, but built for the client
-- target and named 'js' (not 'primjs') so the shipped client DLL carries no
-- engine branding. Rather than duplicate the source, it compiles the
-- ghost-scripting-primjs sources directly.
return function()
	add_dependencies { 'vendor:primjs' }

	-- Reuse the server component's runtime source (no own src/ dir).
	files {
		'../ghost-scripting-primjs/src/**.cpp',
	}
end
