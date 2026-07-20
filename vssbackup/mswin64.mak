#
# mswin64.mak
#
# nmake makefile for vssbackup.exe (native x64, Unicode).
#
# Build from a "x64 Native Tools Command Prompt for VS 2022":
#
#     nmake /f mswin64.mak
#
# Clean:
#
#     nmake /f mswin64.mak clean
#

TARGET   = vssbackup.exe
OBJS     = vssbackup.obj

CC       = cl.exe
LINK     = link.exe

CFLAGS   = /nologo /std:c++20 /EHsc /W4 /WX /Zi /FS /O2 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS
LIBS     = ole32.lib oleaut32.lib vssapi.lib advapi32.lib
LDFLAGS  = /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 /DEBUG /OPT:REF /OPT:ICF

$(TARGET): $(OBJS)
	$(LINK) $(LDFLAGS) /OUT:$(TARGET) $(OBJS) $(LIBS)

vssbackup.obj: vssbackup.cpp
	$(CC) $(CFLAGS) /c vssbackup.cpp

clean:
	-del /q $(TARGET) *.obj *.pdb *.ilk 2>nul
