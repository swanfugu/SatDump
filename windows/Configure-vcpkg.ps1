param([string]$platform="x64-windows") #or x86-windows, arm64-windows
$ErrorActionPreference = "Stop"
$PSDefaultParameterValues['*:ErrorAction']='Stop'

if(!!(Get-Command 'tf' -ErrorAction SilentlyContinue) -eq $false -and $Env:GITHUB_WORKSPACE -eq $null)
{
    Write-Error "You must run this script within Developer Powershell for Visual Studio"
    exit 1
}
if(Test-Path "$(Split-Path -Parent $MyInvocation.MyCommand.Path)\..\vcpkg" -ErrorAction SilentlyContinue)
{
    Write-Output "$(Split-Path -Parent $MyInvocation.MyCommand.Path)\..\vcpkg already found! Not setting up."
    exit 1
}

if($platform -eq "x64-windows")
{
    $generator = "x64"
    $arch = "AMD64"
}
elseif($platform -eq "x86-windows")
{
    $generator = "Win32"
    $arch = "X86"
}
elseif($platform -eq "arm64-windows")
{
    $generator = "ARM64"
    $arch = "ARM64"
}
else
{
    Write-Error "Unsupported platform: $platform"
    exit 1
}

if($env:PROCESSOR_ARCHITECTURE -ne $arch)
{
    if($env:PROCESSOR_ARCHITECTURE -eq "AMD64")
    {
        $host_triplet = "x64-windows"
    }
    elseif($env:PROCESSOR_ARCHITECTURE -eq "X86")
    {
        $host_triplet = "x86-windows"
    }
    elseif($env:PROCESSOR_ARCHITECTURE -eq "ARM64")
    {
        $host_triplet = "arm64-windows"
    }
    else
    {
        Write-Error "Unsupported host platform: $($env:PROCESSOR_ARCHITECTURE)"
        exit 1
    }
}

#Setup vcpkg
Write-Output "Configuring vcpkg..."
cd "$(Split-Path -Parent $MyInvocation.MyCommand.Path)\.."
git clone https://github.com/microsoft/vcpkg
cd vcpkg
git checkout 68d3499
.\bootstrap-vcpkg.bat

# This version of vcpkg wants a pkg-config from MSYS2 that isn't available for download anymore.
# If there is a MSYS2 around (such as on GitHub), use a current one from there instead.
$msys_pacman="C:\msys64\usr\bin\pacman.exe"
$msys_pkgconfig="C:\msys64\mingw64\bin\pkg-config.exe"
if(Test-Path $msys_pacman)
{
    & $msys_pacman -Sy --noconfirm --needed mingw-w64-x86_64-pkgconf
    if(Test-Path $msys_pkgconfig)
    {
        Write-Output "Using $msys_pkgconfig"
        $env:PKG_CONFIG=$msys_pkgconfig
        $env:VCPKG_KEEP_ENV_VARS="PKG_CONFIG"
    }
}

# The GNOME GitLab does not allow automated downloads anymore. This is the same version, from their GitHub mirror
$libxml2_port="ports\libxml2\portfile.cmake"
$libxml2_new="vcpkg_from_git(`n    OUT_SOURCE_PATH SOURCE_PATH`n    URL https://github.com/GNOME/libxml2`n    REF 954e851e1d8d1f4c1dfbdf043623b3c11a1c723c"
$libxml2_text=(Get-Content -raw $libxml2_port) -replace "(?s)vcpkg_from_gitlab\(.*?HEAD_REF master", $libxml2_new
Set-Content -Encoding ASCII $libxml2_port $libxml2_text

# Install packages, and stop right there with some details if it did not work
function Install-Packages([string[]]$packages, [bool]$required=$true)
{
    .\vcpkg install --triplet $platform --keep-going $packages | Out-Host
    if($LASTEXITCODE -eq 0)
    {
        return $true
    }

    Write-Host "================ FAILED : $packages ================"
    Get-ChildItem buildtrees -Recurse -Filter *.log -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 3 | ForEach-Object {
        Write-Host "---- $($_.FullName)"
        Get-Content $_.FullName -Tail 40 | Out-Host
    }
    if($required)
    {
        throw "Could not install : $packages"
    }
    return $false
}

# Core packages. libxml2 is for libiio. No armadillo, as it needs a Fortran compiler that isn't
# available for download anymore either. SatDump has its own solver to use instead.
$null = Install-Packages @("pthreads", "libjpeg-turbo", "tiff", "libpng", "glfw3", "libusb", "fftw3", "libxml2[core,zlib]", "portaudio", "nng", "zstd", "opencl", "curl[schannel]")

# Only for some GEONETCast and official products
if(-not (Install-Packages @("hdf5") $false))
{
    $null = Install-Packages @("hdf5[core,zlib]") $false
}

# Entirely for UHD...
if($platform -eq "x64-windows" -or $platform -eq "x86-windows")
{
    $null = Install-Packages @("boost-chrono", "boost-date-time", "boost-filesystem", "boost-program-options", "boost-system", "boost-serialization", "boost-thread",
                               "boost-test", "boost-format", "boost-asio", "boost-math", "boost-graph", "boost-units", "boost-lockfree", "boost-circular-buffer",
                               "boost-assign", "boost-dll")
}

# That was for vcpkg only
Remove-Item Env:PKG_CONFIG, Env:VCPKG_KEEP_ENV_VARS -ErrorAction SilentlyContinue

# Some sources forget to include chrono, which recent compilers do not forgive
function Add-Chrono([string[]]$files)
{
    foreach($file in $files)
    {
        $text = Get-Content -raw $file
        Set-Content -Encoding UTF8 $file "#include <chrono>`n$text"
    }
}

#Start Building Dependencies
$null = mkdir build
cd build
$build_args="-DCMAKE_TOOLCHAIN_FILE=$($(Get-Item ..\scripts\buildsystems\vcpkg.cmake).FullName)", "-DVCPKG_TARGET_TRIPLET=$platform", "-DCMAKE_INSTALL_PREFIX=$($(Get-Item ..\installed\$platform).FullName)", "-DCMAKE_BUILD_TYPE=Release", "-A", $generator
$standard_include=$(Get-Item ..\installed\$platform\include).FullName
$pthread_lib=$(Get-Item ..\installed\$platform\lib\pthreadVC3.lib).FullName
$libusb_include=$(Get-Item ..\installed\$platform\include\libusb-1.0).FullName
$libusb_lib=$(Get-Item ..\installed\$platform\lib\libusb-1.0.lib).FullName
if($env:PROCESSOR_ARCHITECTURE -ne $arch)
{
    $build_args += "-DCMAKE_SYSTEM_NAME=Windows", "-DCMAKE_SYSTEM_PROCESSOR=$arch", "-DCMAKE_CROSSCOMPILING=ON", "-DVCPKG_USE_HOST_TOOLS=ON", "-DVCPKG_HOST_TRIPLET=$host_triplet"
}

#TEMPORARY: Use an unmerged PR of LibUSB to allow setting RAW_IO on USB transferrs. This is needed to
#           prevent sample drops on some Windows machines with USB SDRs
Write-Output "Building libusb..."
git clone https://github.com/HannesFranke-smartoptics/libusb -b raw_io_v2
cd libusb\msvc
(Get-Content -raw Base.props) -replace "<TreatWarningAsError>true<", "<TreatWarningAsError>false<" | Set-Content -Encoding UTF8 Base.props #Newer compilers have more warnings
msbuild -m -v:m -p:Platform=$generator,Configuration=Release .\libusb.sln
msbuild -m -v:m -p:Platform=$generator,Configuration=Debug .\libusb.sln
$toolset_used=$(get-childitem ..\build\)[0].Name
cp -Force ..\build\$toolset_used\$generator\Release\dll\libusb-1.0.dll ..\..\..\installed\$platform\bin
cp -Force ..\build\$toolset_used\$generator\Release\dll\libusb-1.0.pdb ..\..\..\installed\$platform\bin
cp -Force ..\build\$toolset_used\$generator\Release\dll\libusb-1.0.lib ..\..\..\installed\$platform\lib
cp -Force ..\build\$toolset_used\$generator\Debug\dll\libusb-1.0.dll ..\..\..\installed\$platform\Debug\bin
cp -Force ..\build\$toolset_used\$generator\Debug\dll\libusb-1.0.pdb ..\..\..\installed\$platform\Debug\bin
cp -Force ..\build\$toolset_used\$generator\Debug\dll\libusb-1.0.lib ..\..\..\installed\$platform\Debug\lib
cp -force ..\libusb\libusb.h ..\..\..\installed\$platform\include
cd ..\..
rm -recurse -force libusb

Write-Output "Building cpu_features..."
git clone https://github.com/google/cpu_features # -b 0.9.1 (not released as of this writing)
cd cpu_features
git checkout 6aecde5
$null = mkdir build
cd build
cmake $build_args -DBUILD_TESTING=OFF -DBUILD_EXECUTABLE=OFF ..
cmake --build . --config Release
cmake --install .
cd ..\..
rm -recurse -force cpu_features

Write-Output "Building Volk..."
#git clone https://github.com/gnuradio/volk --depth 1 -b v3.1.2
git clone https://github.com/JVital2013/volk --depth 1 -b win-arm64 #Patches to fix NEON support on Windows
cd volk
$null = mkdir build
cd build
cmake $build_args -DENABLE_TESTING=OFF -DENABLE_MODTOOL=OFF ..
cmake --build . --config Release
cmake --install .
cd ..\..
rm -recurse -force volk

Write-Output "Building Airspy..."
#git clone https://github.com/airspy/airspyone_host --depth 1 #-b v1.0.10
git clone https://github.com/JVital2013/airspyone_host -b rawio #Enables RAW_IO to avoid sample drops
cd airspyone_host\libairspy
$null = mkdir build
cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" -DTHREADS_PTHREADS_WIN32_LIBRARY="$($pthread_lib)" ..
cmake --build . --config Release
cmake --install .
cd ..\..\..
rm -recurse -force airspyone_host

Write-Output "Building Airspy HF..."
#git clone https://github.com/airspy/airspyhf --depth 1 #-b 1.6.8
git clone https://github.com/JVital2013/airspyhf -b rawio #Enables RAW_IO to avoid sample drops
cd airspyhf\libairspyhf
$null = mkdir build
cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" -DTHREADS_PTHREADS_WIN32_LIBRARY="$($pthread_lib)" ..
cmake --build . --config Release
cmake --install .
cd ..\..\..
rm -recurse -force airspyhf

Write-Output "Building RTL-SDR..."
#git clone https://github.com/osmocom/rtl-sdr --depth 1 -b v2.0.2
git clone https://github.com/JVital2013/librtlsdr -b rawio #Enables RAW_IO to avoid sample drops
cd librtlsdr
$null = mkdir build
cd build
cmake $build_args -DLIBUSB_INCLUDE_DIRS="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" -DTHREADS_PTHREADS_INCLUDE_DIR="$($standard_include)" -DTHREADS_PTHREADS_LIBRARY="$($pthread_lib)" ..
cmake --build . --config Release
cmake --install .
cd ..\..
rm -recurse -force librtlsdr

Write-Output "Building HackRF..."
#git clone https://github.com/greatscottgadgets/hackrf --depth 1 -b v2024.02.1
git clone https://github.com/JVital2013/hackrf -b rawio #Enables RAW_IO to avoid sample drops
cd hackrf\host\libhackrf
$null = mkdir build
cd build
cmake $build_args -DLIBUSB_INCLUDE_DIR="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" -DTHREADS_PTHREADS_WIN32_LIBRARY="$($pthread_lib)" ..
cmake --build . --config Release
cmake --install .
cd ..\..\..\..
rm -recurse -force hackrf

Write-Output "Building libiio..."
git clone https://github.com/analogdevicesinc/libiio --depth 1 -b v0.25
cd libiio
(Get-Content -raw CMakeLists.txt) -replace "check_symbol_exists\(libusb_get_version libusb.h HAS_LIBUSB_GETVERSION\)", "" | Set-Content -Encoding ASCII CMakeLists.txt #Needed for cross-compilation only
$null = mkdir build
cd build
cmake $build_args -DWITH_IIOD=OFF -DWITH_TESTS=OFF -DWITH_ZSTD=ON -DLIBUSB_INCLUDE_DIR="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" ..
cmake --build . --config Release
cmake --install .
cd ..\..
rm -recurse -force libiio

Write-Output "Building libad9361-iio..."
git clone https://github.com/analogdevicesinc/libad9361-iio --depth 1 -b v0.3
cd libad9361-iio
$null = mkdir build
cd build
cmake $build_args -DLIBIIO_LIBRARIES="$($(Get-Item ..\..\..\installed\$platform\lib\libiio.lib).FullName)" -DENABLE_PACKAGING=OFF ..
cmake --build . --config Release
cmake --install .
cd ..\..
rm -recurse -force libad9361-iio

# Not compatible with ARM at this time
if($platform -eq "x64-windows" -or $platform -eq "x86-windows")
{
    Write-Output "Building LimeSuite..."
    # Only needed for the LimeSDR USB, and may not be available
    $fx3_arg = @()
    try
    {
        curl.exe -fsSL -o FX3-SDK.zip "https://www.satdump.org/FX3-SDK.zip"
        Expand-Archive FX3-SDK.zip .
        $fx3_arg = @("-DFX3_SDK_PATH=$($(Get-Item .\FX3-SDK).FullName)")
    }
    catch
    {
        Write-Warning "Could not get the FX3 SDK. The LimeSDR USB will not be supported!"
    }
    git clone https://github.com/myriadrf/LimeSuite --depth 1 -b v23.11.0
    cd LimeSuite
    Add-Chrono src\lms7002m_mcu\MCU_BD.cpp, src\protocols\fifo.h, src\protocols\Streamer.cpp
    $null = mkdir build-dir
    cd build-dir
    cmake $build_args -DENABLE_GUI=OFF $fx3_arg ..
    cmake --build . --config Release
    cmake --install .
    cd ..\..
    rm -recurse -force LimeSuite
}

Write-Output "Building bladeRF..."
git clone https://github.com/Nuand/bladeRF --depth 1 -b 2024.05
cd bladeRF\host
Clear-Content cmake/modules/FindLibPThreadsWin32.cmake
Clear-Content cmake/modules/FindLibUSB.cmake
(Get-Content -raw CMakeLists.txt) -replace "(?ms)find_package\(LibPThreadsWin32\).*endif\(LIBUSB_FOUND\)", "" | Set-Content -Encoding ASCII CMakeLists.txt
$null = mkdir build
cd build
cmake $build_args $fx3_arg -DTREAT_WARNINGS_AS_ERRORS=OFF -DLIBPTHREADSWIN32_INCLUDE_DIRS="$($standard_include)" -DLIBUSB_INCLUDE_DIRS="$($libusb_include)" -DLIBUSB_LIBRARIES="$($libusb_lib)" -DLIBPTHREADSWIN32_LIBRARIES="$($pthread_lib)" -DTEST_LIBBLADERF=OFF -DLIBUSB_FOUND=ON -DLIBPTHREADSWIN32_FOUND=ON -DLIBUSB_VERSION="$($(ls ..\..\..\..\installed\vcpkg\info\libusb*).BaseName.split('_')[1])" ..
cmake --build . --config Release
cmake --install .
cd ..\..\..
rm -recurse -force bladeRF

# Not compatible with ARM at this time
if($platform -eq "x64-windows" -or $platform -eq "x86-windows")
{
    rm -recurse -force -erroraction silentlycontinue FX3-SDK, FX3-SDK.zip
    Write-Output "Building UHD..."
    git clone https://github.com/EttusResearch/uhd --depth 1 -b v4.7.0.0
    cd uhd\host
    Add-Chrono lib\rfnoc\ctrlport_endpoint.cpp, lib\rfnoc\rfnoc_rx_streamer.cpp
    $null = mkdir build
    cd build
    # Use the Python in the PATH, which has mako, and not just the newest one installed
    $python = (Get-Command python).Source
    cmake $build_args -DPYTHON_EXECUTABLE="$python" -DENABLE_MAN_PAGES=OFF -DENABLE_MANUAL=OFF -DENABLE_PYTHON_API=OFF -DENABLE_EXAMPLES=OFF -DENABLE_UTILS=OFF -DENABLE_TESTS=OFF ..
    cmake --build . --config Release
    cmake --install .
    cd ..\..\..
    rm -recurse -force uhd
}

cd ..
rm -recurse -force build

#Clean Up (Some packages are silly)
mv installed\$platform\lib\*.dll installed\$platform\bin\
mv installed\$platform\bin\*.lib installed\$platform\lib\
cd ..

# Check everything that should be there is
$missing = @()
$plugin_args = @()
$sdr_libs = [ordered]@{
    "AIRSPY"   = @("airspy.dll")
    "AIRSPYHF" = @("airspyhf.dll")
    "RTLSDR"   = @("rtlsdr.dll")
    "HACKRF"   = @("hackrf.dll")
    "PLUTOSDR" = @("libiio.dll", "libad9361.dll")
    "LIMESDR"  = @("LimeSuite.dll")
    "BLADERF"  = @("bladeRF.dll")
    "USRP"     = @("uhd.dll")
}
foreach($sdr in $sdr_libs.Keys)
{
    foreach($dll in $sdr_libs[$sdr])
    {
        $lib = $dll -replace "\.dll$", ".lib"
        if(-not (Test-Path "vcpkg\installed\$platform\bin\$dll") -or -not (Test-Path "vcpkg\installed\$platform\lib\$lib"))
        {
            $missing += $sdr
            $plugin_args += "-DPLUGIN_$($sdr)_SDR_SUPPORT=OFF"
            break
        }
    }
}
# Build SatDump without what is missing, rather than not at all
Set-Content -Encoding ASCII vcpkg\plugin_args.txt $plugin_args
if($missing.Count -gt 0)
{
    Write-Output "::warning::These SDRs won't be supported, as their libraries could not be built : $missing"
}
if(-not (Test-Path "vcpkg\installed\$platform\lib\volk.lib"))
{
    throw "Volk was not built!"
}

# Otherwise, this would be the exit code of the last command, even if it was optional
exit 0
