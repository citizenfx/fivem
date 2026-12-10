return {
	include = function()
		includedirs "../vendor/stb/"

		add_dependencies 'vendor:zlib'
	end,

	run = function()
		language "C++"
		kind "StaticLib"

		files
		{
			"components/extra-natives-five/src/stb_image_write_impl.cpp",
		}
	end
}
