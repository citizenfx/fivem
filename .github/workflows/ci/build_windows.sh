pwsh ./fxd.ps1 get-chrome
./prebuild.cmd

pwsh ./fxd.ps1 gen -game $PROGRAM

# Locate MSBuild through vswhere (shipped in code/tools/ci, same lookup as fxd gen and cfxSetupVS)
# instead of a hard-coded Visual Studio path. A missing path made bash exit with code 127
# whenever the runner image's Visual Studio version or edition changed.
VS_INSTALL_DIR=$(./code/tools/ci/vswhere.exe -latest -prerelease -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | tr -d '\r')

if [[ -z "$VS_INSTALL_DIR" ]]; then
	echo "::error::Could not find a Visual Studio installation with the x64 C++ build tools"
	exit 1
fi

MSBUILD="$(cygpath -u "$VS_INSTALL_DIR")/MSBuild/Current/Bin/MSBuild.exe"

if [[ ! -f "$MSBUILD" ]]; then
	echo "::error::MSBuild not found at $MSBUILD"
	exit 1
fi

echo "Using MSBuild: $MSBUILD"

cd code/build/$PROGRAM/$([[ $PROGRAM = server ]] && echo windows || echo '')

"$MSBUILD" CitizenMP.sln -t:build -restore -p:RestorePackagesConfig=true -p:preferredtoolarchitecture=x64 -p:configuration=release -maxcpucount:4 -v:q -fl1 "-flp1:logfile=errors.log;errorsonly"
MSBUILD_ERROR=$?

if [[ $MSBUILD_ERROR -eq 0 ]]; then
	echo Successfully build $PROGRAM
else
	RED=$'\e[31m'
	
	echo "::error::Failed to build $PROGRAM, MSBuild returned with error code: $MSBUILD_ERROR"
	while IFS= read -r LINE; do echo "$RED$LINE"; done < errors.log
	
	exit $MSBUILD_ERROR
fi
