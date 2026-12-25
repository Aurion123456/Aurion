CXX = cl.exe
AS = ml64.exe
RC = rc.exe
LD = link.exe

OUT_DIR = build
OBJ_DIR = $(OUT_DIR)\obj
DLL = $(OUT_DIR)\RobloxPlayerBeta.dll
TEST_EXE = $(OUT_DIR)\emulator_tests.exe

CXXFLAGS = /nologo /std:c++20 /O2 /MT /EHsc /W4 /WX- /Oy- /D_CRT_SECURE_NO_WARNINGS /Isrc /Fo"$(OBJ_DIR)\\"
LIBS = kernel32.lib user32.lib advapi32.lib bcrypt.lib iphlpapi.lib ws2_32.lib

HEADERS = \
	src\zstd.hpp \
	src\crypto.hpp \
	src\module_trust.hpp \
	src\config.hpp \
	src\detlog.hpp \
	src\emu_control.hpp \
	src\emu_api.hpp \
	src\hooks.hpp \
	src\hwid.hpp \
	src\image.hpp \
	src\init.hpp \
	src\probes.hpp \
	src\profile.hpp \
	src\resolver.hpp \
	src\services.hpp \
	src\state.hpp \
	src\util.hpp \
	src\violation.hpp \
	src\win.hpp

CORE_OBJS = \
	$(OBJ_DIR)\zstd.obj \
	$(OBJ_DIR)\crypto.obj \
	$(OBJ_DIR)\module_trust.obj \
	$(OBJ_DIR)\config.obj \
	$(OBJ_DIR)\detlog.obj \
	$(OBJ_DIR)\emu_control.obj \
	$(OBJ_DIR)\hooks.obj \
	$(OBJ_DIR)\hwid.obj \
	$(OBJ_DIR)\image.obj \
	$(OBJ_DIR)\init.obj \
	$(OBJ_DIR)\probes.obj \
	$(OBJ_DIR)\profile.obj \
	$(OBJ_DIR)\resolver.obj \
	$(OBJ_DIR)\services.obj \
	$(OBJ_DIR)\state.obj \
	$(OBJ_DIR)\util.obj \
	$(OBJ_DIR)\violation.obj \
	$(OBJ_DIR)\probe_asm.obj

DLL_OBJS = $(CORE_OBJS) $(OBJ_DIR)\dllmain.obj
RES_FILE = $(OBJ_DIR)\resources.res

all: dirs $(DLL)

dirs:
	@if not exist "$(OUT_DIR)" mkdir "$(OUT_DIR)"
	@if not exist "$(OBJ_DIR)" mkdir "$(OBJ_DIR)"

{src}.cpp{$(OBJ_DIR)}.obj::
	$(CXX) $(CXXFLAGS) /c $<

$(CORE_OBJS): $(HEADERS)
$(OBJ_DIR)\dllmain.obj: $(HEADERS)

$(OBJ_DIR)\probe_asm.obj: src\probe_asm.asm
	$(AS) /nologo /c /Fo"$(OBJ_DIR)\probe_asm.obj" src\probe_asm.asm

$(RES_FILE): src\resources.rc src\version.rc assets\payload.zst
	$(RC) /nologo /fo"$(RES_FILE)" src\resources.rc

$(DLL): $(DLL_OBJS) $(RES_FILE)
	$(LD) /nologo /DLL /OUT:"$(DLL)" $(DLL_OBJS) $(RES_FILE) $(LIBS)

test: dirs $(TEST_EXE)
	"$(TEST_EXE)"

$(OBJ_DIR)\test_main.obj: src\test_main.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) /c src\test_main.cpp

$(TEST_EXE): $(CORE_OBJS) $(OBJ_DIR)\test_main.obj
	$(LD) /nologo /OUT:"$(TEST_EXE)" $(CORE_OBJS) $(OBJ_DIR)\test_main.obj $(LIBS)

clean:
	@if exist "$(OUT_DIR)" rmdir /s /q "$(OUT_DIR)"
