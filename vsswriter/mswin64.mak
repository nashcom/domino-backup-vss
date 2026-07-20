#
# mswin64.mak
#
# nmake makefile for vsswriter.exe (native x64).
# Nash!Com / Daniel Nashed
#
# Build from a "x64 Native Tools Command Prompt for VS 2022":
#
#     nmake /f mswin64.mak
#
# Clean:
#
#     nmake /f mswin64.mak clean
#

TARGET   = vsswriter.exe
OBJS     = vsswriter.obj

CC       = cl.exe
LINK     = link.exe

CFLAGS   = -nologo -D_MT -MT /Zi /FS /Ot /O2 /Ob2 /Oy- -Gd /Gy /GF /Gs4096 /GS- /favor:INTEL64 /EHsc /Zc:wchar_t- -Zl -W1 -DNT -DW32 -DW -DW64 -DND64 -D_AMD64_ -DDTRACE -D_CRT_SECURE_NO_WARNINGS -DND64SERVER -DPRODUCTION_VERSION
LIBS     = msvcrt.lib user32.lib VssApi.lib
LDFLAGS  = /SUBSYSTEM:CONSOLE

$(TARGET): $(OBJS)
	$(LINK) $(LDFLAGS) /OUT:$(TARGET) $(OBJS) $(LIBS)

vsswriter.obj: vsswriter.cpp vsswriter.hpp
	$(CC) $(CFLAGS) /c vsswriter.cpp

clean:
	-del /q $(TARGET) *.obj *.pdb *.ilk 2>nul
