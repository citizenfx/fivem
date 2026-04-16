return {
	include = function()
		includedirs "../vendor/libwebp/src/"
	end,

	run = function()
		targetname "webp"
		language "C"
		kind "StaticLib"

		includedirs { "../vendor/libwebp/" }

		defines { 'WEBP_USE_THREAD' }

		files_project '../vendor/libwebp/' {
			'sharpyuv/*.c',
			'src/dec/*.c',
			'src/dsp/*.c',
			'src/enc/*.c',
			'src/utils/*.c',
		}
	end
}
