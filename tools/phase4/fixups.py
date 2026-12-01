"""Source fixes so every AVP2-Reconstructed engine unit compiles with a modern clang (zig).

Applied by try_build.sh to its own copies of the sources (the AVP2-Reconstructed checkout and avp2src's LT2 SDK
are never changed). Each fix is an exact text replacement that must apply once; a fix that no longer applies
stops the build, so an upstream change is noticed. All are VC6-era C++ that VC6 accepted and clang does not;
none changes what the code does, except where marked.

    fixups.py <work dir>      (the dir holding repo/ and build/proj/LT2/)
"""
import os, re, sys

W = sys.argv[1] if len(sys.argv) > 1 else '.'
R = os.path.join(W, 'repo')
L = os.path.join(W, 'build', 'proj', 'LT2')

FIXES = [
    # VC6 let a constructor be called by name as a statement (it made and dropped a temporary). The base is
    # already constructed, so the call does nothing.
    (L, 'lithshared/lith/baselistcounter.h',
     'CBaseListCounter() { m_nCount = 0; CBaseList::CBaseList(); };',
     'CBaseListCounter() { m_nCount = 0; };'),
    # Dependent type names need "typename".
    (L, 'lithshared/wonapi/WONCommon/BiMap.h',
     'typedef std::multimap<Val, KeyMap::iterator, ValMapPred> ValMap;\n\ttypedef KeyMap::iterator KeyItr;\n\ttypedef ValMap::iterator ValItr;',
     'typedef std::multimap<Val, typename KeyMap::iterator, ValMapPred> ValMap;\n\ttypedef typename KeyMap::iterator KeyItr;\n\ttypedef typename ValMap::iterator ValItr;'),
    # Members of a dependent base need "this->".
    (L, 'lithshared/wonapi/WONCommon/SmartPtr.h',
     '\tT* operator->() const { return mObject; }\n\toperator T*() const { return mObject; }\n\n\tT* get() const { return mObject; }',
     '\tT* operator->() const { return this->mObject; }\n\toperator T*() const { return this->mObject; }\n\n\tT* get() const { return this->mObject; }'),
    # std::exception's destructor is throw(); a class with a std::string member needs to say so too.
    (L, 'lithshared/wonapi/WONCrypt/BigInteger.h',
     'ArithmeticException(const std::string &theWhat) { what = theWhat; }',
     'ArithmeticException(const std::string &theWhat) { what = theWhat; }\n\t~ArithmeticException() throw() { }'),
    (L, 'lithshared/wonapi/WONCommon/ReadBuffer.h',
     'ReadBufferException(const std::string &theWhat) { what = theWhat; }',
     'ReadBufferException(const std::string &theWhat) { what = theWhat; }\n\t~ReadBufferException() throw() { }'),
    # A literal can't bind to a non-const reference: stream << '*'.
    (L, 'sdk/inc/iltstream.h',
     'ILTStream&\t\t\toperator<<(T &toWrite) ',
     'ILTStream&\t\t\toperator<<(const T &toWrite) '),
    # fgets returns a pointer.
    (R, 'src/client/consolecommands.cpp',
     'if ( fgets( aBuffer, MAX_CONSOLE_TEXTLEN, fInput ) > 0 )',
     'if ( fgets( aBuffer, MAX_CONSOLE_TEXTLEN, fInput ) != 0 )'),
    # WriteString takes char * (it doesn't write to it).
    (R, 'src/kernel/net/sys/win/udpdriver.cpp',
     'pReply->WriteString(m_pSessionName ? m_pSessionName : "");',
     'pReply->WriteString(m_pSessionName ? m_pSessionName : (char *)"");'),
]

# Header names in a different case (Windows doesn't care).
LINKS = [
    (L, 'lithshared/controlfilemgr/ControlFileMgr.h', 'controlfilemgr.h'),
]

# Units that need a header forced in front (-include), by unit: see try_build.sh.
#   winconsole_impl.cpp uses VC6's min/max macros from windows.h; model_load.cpp calls Sleep without
#   windows.h; exceptionhandler.cpp and client.cpp (WinMain) use __try/__except, which clang can't lower for
#   32-bit mingw: CHANGED BEHAVIOUR, the crash handler is not installed (avp2m_seh_off.h).
FORCE = {
    'src/client/sys/win/winconsole_impl.cpp': 'avp2m_minmax.h',
    'src/model/model_load.cpp': 'avp2m_windows.h',
    'src/client/exceptionhandler.cpp': 'avp2m_seh_off.h',
    'src/kernel/sys/win/client.cpp': 'avp2m_seh_off.h',
    # WON's RawBuffer is std::basic_string<unsigned char>: VC6's library had a generic char_traits, libc++ has
    # only the standard ones.
    'src/client/clientmgr.cpp': 'avp2m_char_traits.h',
    'src/server/servermgr.cpp': 'avp2m_char_traits.h',
}

if __name__ == '__main__':
    bad = 0
    for root, rel, old, new in FIXES:
        p = os.path.join(root, rel)
        s = open(p, encoding='latin-1', newline='').read()
        # the sources have CRLF line ends
        crlf = '\r\n' in s
        o, n = (old.replace('\n', '\r\n'), new.replace('\n', '\r\n')) if crlf else (old, new)
        if s.count(o) != 1:
            print('fix does not apply:', rel, repr(old[:60]))
            bad += 1
            continue
        open(p, 'w', encoding='latin-1', newline='').write(s.replace(o, n))
    # The SDK headers ask the linker for Monolith's prebuilt libraries (#pragma comment(lib, "\\proj\\libs\\...")).
    # Their code is in the engine source (src/lithshared), so the requests are dropped.
    npr = 0
    for d, _, fs in os.walk(L):
        for f in fs:
            if f.lower().endswith(('.h', '.hpp')):
                p = os.path.join(d, f)
                s = open(p, encoding='latin-1', newline='').read()
                t = re.sub(r'(?im)^(\s*)#pragma\s+comment\s*\(\s*lib\s*,\s*"\\\\proj\\\\libs[^\n]*', r'\1/* avp2m: prebuilt lib request dropped */', s)
                if t != s:
                    open(p, 'w', encoding='latin-1', newline='').write(t); npr += 1
    print('headers with prebuilt-lib requests dropped:', npr)
    for root, rel, target in LINKS:
        p = os.path.join(root, rel)
        if not os.path.exists(p):
            os.symlink(target, p)
    print('fixes applied:', len(FIXES) - bad, 'of', len(FIXES))
    sys.exit(1 if bad else 0)
