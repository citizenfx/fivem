local a = ...

return {
	include = function()
		includedirs { "../vendor/zlib/" }
	end,

	run = function()
		language "C"
		kind "StaticLib"
		
		if a then
			staticruntime "On"
		end

		files { "../vendor/zlib/*.c", "../vendor/zlib/*.h" }
		excludes { "../vendor/zlib/example.c", "../vendor/zlib/minigzip.c" }

		if os.istarget('windows') then
			defines { "WIN32" }
		else
			-- Previously not having these caused warnings (-Wimplicit-function-declaration) 
			-- now in clang 16 and above its an errors			
			defines { 'HAVE_UNISTD_H' }
		end
	end
}
