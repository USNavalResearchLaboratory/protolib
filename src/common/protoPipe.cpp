/**
* @file protoPipe.cpp
* 
* @brief Provides a cross-platform interprocess communication mechanism for 
*  Protolib using Unix-domain sockets (UNIX) or similar locally bound sockets mechanisms (WIN32). 
*  This class extends the "ProtoSocket" class to support "LOCAL" domain interprocess communications
*/
#include "protoPipe.h"
#include "protoDebug.h"

#ifdef WIN32
#include <winreg.h>
#include <tchar.h>
#else
#include <unistd.h>  // for unlink(), close()
#include <sys/un.h>  // for unix domain sockets
#include <sys/stat.h>
#include <stdlib.h>  // for mkstemp()
#ifdef NO_SCM_RIGHTS
#undef SCM_RIGHTS
#endif  // NO_SCM_RIGHTS
#define CLI_PERM    S_IRWXU
#endif // if/else WIN32

#ifdef WIN32
// A listening pipe records its port under "Software\\Protokit" in HKEY_LOCAL_MACHINE, which
// needs Administrator; without it, under HKEY_CURRENT_USER instead.  Connect() looks in both.
static const HKEY PROTO_PIPE_ROOTS[2] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};

static void ProtoPipeRegistryRemove(HKEY root, LPCTSTR namePtr)
{
    HKEY hKey;
    if (ERROR_SUCCESS == RegOpenKeyEx(root, _T("Software\\Protokit"), 0, KEY_SET_VALUE, &hKey))
    {
        RegDeleteValue(hKey, namePtr);  // nothing to remove is fine
        RegCloseKey(hKey);
    }
}
#endif // WIN32

ProtoPipe::ProtoPipe(Type theType)
 : ProtoSocket((MESSAGE == theType) ? UDP : TCP),
#ifdef WIN32
   named_event_handle(INVALID_HANDLE_VALUE)
#else  // UNIX
   unlink_tried(false)
#endif // if/else WIN32/UNIX
{
    domain = LOCAL;
    path[0] = '\0';
}

ProtoPipe::~ProtoPipe()
{
    Close();
}

#ifdef WIN32

void ProtoPipe::Close()
{
    if (IsOpen())
    {
        ProtoSocket::Close();
        // Remove registry entry if we're a listener
        if ('\0' != path[0])
        {
#ifdef _UNICODE
            wchar_t wideBuffer[PATH_MAX];
            mbstowcs(wideBuffer, path, strlen(path)+1);
            LPCTSTR namePtr = wideBuffer;
#else
            LPCSTR namePtr = path;
#endif // if/else _UNICODE
            // Our entry is in one of the two (see Listen()); the name is ours while our event exists
            for (int i = 0; i < 2; i++)
                ProtoPipeRegistryRemove(PROTO_PIPE_ROOTS[i], namePtr);
        }
        if (INVALID_HANDLE_VALUE != named_event_handle)
        {
            CloseHandle(named_event_handle);
            named_event_handle = INVALID_HANDLE_VALUE;
        }
    }  // end if IsOpen()
}  // end ProtoPipe::Close()

/**
 * Setup event handles and overlapped structures. Set up pipes.
 * Start overlapped notifications and initiate overlapped I/O.  
 */

bool ProtoPipe::Listen(const char* theName)
{
    // This "pipe" implementation uses the WIN32 registry to find "local" sockets
    // which are used to provide interprocess "pipe" connectivity
    if (NULL != named_event_handle) CloseHandle(named_event_handle);

    // 1) Try to open named event for "theName"
    char pipeName[MAX_PATH];
    strcpy(pipeName, "Global\\protoPipe-");
    strncat(pipeName, theName, MAX_PATH - strlen(pipeName));
#ifdef _UNICODE
    wchar_t wideBuffer[MAX_PATH];
    mbstowcs(wideBuffer, pipeName, strlen(pipeName)+1);
    LPCTSTR namePtr = wideBuffer;
#else
    LPCTSTR namePtr = pipeName;
#endif // if/else _UNICODE
	named_event_handle = CreateEvent(NULL, TRUE, TRUE, namePtr);
    if (NULL == named_event_handle)
    {
        named_event_handle = INVALID_HANDLE_VALUE;
        PLOG(PL_ERROR, "ProtoPipe::Listen() CreateEvent() error: %s\n", ::GetErrorString());
        return false;
    }
    else if (ERROR_ALREADY_EXISTS == GetLastError())
    {
        PLOG(PL_ERROR, "ProtoPipe::Listen() error: pipe already exists\n");
        Close();
        return false;
    }

    // 2) Open/Listen
    if (ProtoSocket::Listen())
    {
        // Make a registry entry so "connecting" pipes can find the port number
        HKEY hKey;
	    DWORD dwAction;
		long theError = 0;

        int rootIndex = 0;
        LONG result = ERROR_ACCESS_DENIED;
        for (; rootIndex < 2; rootIndex++)
        {
            result = RegCreateKeyEx(PROTO_PIPE_ROOTS[rootIndex],
                                    _T("Software\\Protokit"),
                                    0L,
                                    NULL,
                                    REG_OPTION_NON_VOLATILE,
                                    KEY_ALL_ACCESS,
                                    NULL,
                                    &hKey,
                                    &dwAction);
            if (ERROR_SUCCESS == result) break;  // else try the current user's (no Administrator needed)
        }
	    if (ERROR_SUCCESS == result)
	    {
#ifdef _UNICODE
            mbstowcs(wideBuffer, theName, strlen(theName)+1);
            namePtr = wideBuffer;
#else
            namePtr = theName;
#endif // if/else _UNICODE;
            DWORD thePort = (DWORD)ProtoSocket::GetPort();
            if (ERROR_SUCCESS != RegSetValueEx(hKey, namePtr, 0L, REG_DWORD, 
                                               (BYTE*)&thePort, sizeof(DWORD)))
			{
				PLOG(PL_ERROR, "ProtoPipe::Listen() RegSetValueEx() error: %s\n", ::GetErrorString());
                RegCloseKey(hKey);
                Close();
                return false;
			}
            RegCloseKey(hKey);
            // An entry of this name left in the other place (a listener that did not close) would be found first or mislead
            ProtoPipeRegistryRemove(PROTO_PIPE_ROOTS[1 - rootIndex], namePtr);
        }
        else
		{
            PLOG(PL_ERROR, "ProtoPipe::Listen() RegCreateKeyEx() error: %s\n", ::GetErrorString());
            Close();
            return false;
        }
    }
    else
    {
        PLOG(PL_ERROR, "ProtoPipe::Listen() error listening to socket\n");
        Close();
        return false;
    }
    // Save our named event path name
    strncpy(path, theName, PATH_MAX);
    return true;
}  // ProtoPipe::Listen()

bool ProtoPipe::Accept(ProtoPipe* thePipe)
{
    return ProtoSocket::Accept(static_cast<ProtoSocket*>(thePipe));
}  // end ProtoPipe::Accept()


bool ProtoPipe::Connect(const char* theName)
{
    // 1) Open the named event given the pipe name
    // This "pipe" implementation uses the registry to find "local" sockets
    // which are used to provide interprocess "pipe" connectivity
    if (INVALID_HANDLE_VALUE != named_event_handle) CloseHandle(named_event_handle);

    // 1) Try to open name event of using given name
    char pipeName[MAX_PATH];
    strcpy(pipeName, "Global\\protoPipe-");
    strncat(pipeName, theName, MAX_PATH - strlen(pipeName));
#ifdef _UNICODE
    wchar_t wideBuffer[MAX_PATH];
    mbstowcs(wideBuffer, pipeName, strlen(pipeName)+1);
    LPCTSTR namePtr = wideBuffer;
#else
    LPCTSTR namePtr = pipeName;
#endif // if/else _UNICODE

    named_event_handle = OpenEvent(EVENT_ALL_ACCESS, FALSE, namePtr);
    if (NULL != named_event_handle)
    {
        CloseHandle(named_event_handle);
        named_event_handle = INVALID_HANDLE_VALUE;
#ifdef _UNICODE
        mbstowcs(wideBuffer, theName, strlen(theName)+1);
        namePtr = wideBuffer;
#else
        namePtr = theName;
#endif // if/else _UNICODE
        
        // Now find the port number in the registry
        DWORD thePort = 0;
        HKEY hKey;
        LONG result = ERROR_FILE_NOT_FOUND;
        DWORD dwType = REG_NONE;
        for (int i = 0; (i < 2) && (ERROR_SUCCESS != result); i++)
        {
            // HKEY_LOCAL_MACHINE first, then HKEY_CURRENT_USER (see Listen())
            if (ERROR_SUCCESS != RegOpenKeyEx(PROTO_PIPE_ROOTS[i], _T("Software\\Protokit"), 0, KEY_READ, &hKey))
                continue;
            DWORD dwLen = sizeof(DWORD);
            result = RegQueryValueEx(hKey, namePtr, NULL, &dwType, (BYTE*)&thePort, &dwLen);
            RegCloseKey(hKey);
        }
        if (ERROR_SUCCESS != result)
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() error: no registry entry for this pipe (error %ld)\n", result);
            Close();
            return false;
        }
        if (REG_DWORD != dwType)
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() registry entry type mismatch!\n");
            Close();
            return false;
        }
        
        if ((thePort < 1) || (thePort > 0x0ffff))
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() error: bad port value!?\n");
            Close();
            return false;
        }

        // Now connect to loopback address for given port
        ProtoAddress pipeAddr;
        pipeAddr.ResolveFromString("127.0.0.1");
        pipeAddr.SetPort((UINT16)thePort);
        if (!ProtoSocket::Connect(pipeAddr))
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() error connecting socket!\n");
            Close();
            return false;
        }
    }
    else
    {
        PLOG(PL_ERROR, "ProtoPipe::Connect() error (pipe not found): %s\n", ::GetErrorString());
        return false;
    }
    return true;
}  // end ProtoPipe::Connect()

#else  // UNIX
/**
 * This method opens a Unix-domain socket to serve as the ProtoPipe
 */

bool ProtoPipe::Open(const char* theName)
{
    // (TBD) use a semaphore to avoid issue of stale
    // Unix domain socket paths causing Open() to fail ???
    if (IsOpen()) Close();
    char pipeName[PATH_MAX] = {0};
    if(*theName!='/')
    {
#ifdef __ANDROID__
        strcpy(pipeName, "/data/local/var/run/");
#else
        strcpy(pipeName, "/var/run/");
#endif // if/else __ANDROID__
    }
    strncat(pipeName, theName, PATH_MAX-strlen(pipeName));
    struct sockaddr_un sockAddr;
    memset(&sockAddr, 0, sizeof(sockAddr));
    sockAddr.sun_family = AF_UNIX;
    strcpy(sockAddr.sun_path, pipeName);
#ifdef SCM_RIGHTS  /* 4.3BSD Reno and later */
    size_t len = sizeof(sockAddr.sun_len) + sizeof(sockAddr.sun_family) +
	          strlen(sockAddr.sun_path) + 1;
#else
    size_t len = strlen(sockAddr.sun_path) + sizeof(sockAddr.sun_family);
#endif // if/else SCM_RIGHTS    
    int socketType = (UDP == protocol) ? SOCK_DGRAM : SOCK_STREAM;      
    if ((handle = socket(AF_UNIX, socketType, 0)) < 0)
    {
        PLOG(PL_ERROR, "ProtoPipe::Open() socket() error: %s\n", GetErrorString());
        Close();
        return false;   
    }
    if (bind(handle, (struct sockaddr*)&sockAddr,  (socklen_t)len) < 0)
    {
        PLOG(PL_WARN, "ProtoPipe::Open() bind(%s) error: %s\n", pipeName, GetErrorString());
        Close();
        return false; 
    }
    state = IDLE;
    port = 0;
    if (!UpdateNotification())
    {
        PLOG(PL_ERROR, "ProtoPipe::Open() error updating notification\n");
        Close();
        return false;    
    }    
    strncpy(path, theName, PATH_MAX);
    return true;
}  // end ProtoPipe::Open(const char* theName)


void ProtoPipe::Close()
{
    if ('\0' != path[0])
    {
        Unlink(path);
        path[0] = '\0';
    } 
    ProtoSocket::Close();
}  // end ProtoPipe::Close();

void ProtoPipe::Unlink(const char* theName)
{
    char pipeName[PATH_MAX] = {0};
    if(*theName!='/')
    {
#ifdef __ANDROID__
        strcpy(pipeName, "/data/local/var/run/");
#else
        strcpy(pipeName, "/var/run/");
#endif // if/else __ANDROID__
    }
    strncat(pipeName, theName, PATH_MAX - strlen(pipeName));
    unlink(pipeName);
}  // end ProtoPipe::Unlink()

bool ProtoPipe::Listen(const char* theName)
{
    if (IsOpen()) Close();
    if (Open(theName))
    {
        if (TCP == protocol)
        {
            state = LISTENING;
            if (!UpdateNotification())
            {
                PLOG(PL_ERROR, "ProtoSocket::Listen() error updating notification\n");
                Close();
                return false;
            }
            if (listen(handle, 5) < 0)
            {
                PLOG(PL_ERROR, "ProtoSocket:Listen() listen() error: %s\n", GetErrorString());
                Close();
                return false;
            }
        }
        return true;    
    }
    else
    {
        if (Connect(theName))
        {
            Close();
            PLOG(PL_WARN, "ProtoPipe::Listen() error: name already in use\n");
            return false;
        }
        else
        {
#ifndef WIN32
            if (unlink_tried)
            {
                unlink_tried = false;
            }
            else
            {
                Unlink(theName);
                unlink_tried = true;
                if (Listen(theName))
                { 
                    unlink_tried = false;
                    return true;
                }
                unlink_tried = false;
            }
#endif       
            PLOG(PL_ERROR, "ProtoPipe::Listen() error opening pipe\n");     
        }
        return false;
    }   
}  // end ProtoPipe::Listen

bool ProtoPipe::Accept(ProtoPipe* thePipe)
{
    return ProtoSocket::Accept(static_cast<ProtoSocket*>(thePipe));   
}  // end ProtoPipe::Accept()

bool ProtoPipe::Connect(const char* theName)
{
    // (TBD) Don't "bind()" connecting sockets???
    // Open a socket as needed
    if (!IsOpen())
    {
        char pipeName[PATH_MAX];
#ifdef __ANDROID__
        strcpy(pipeName, "/data/local/var/run/protoSocketXXXXXX");
#else
        strcpy(pipeName, "/var/run/protoSocketXXXXXX");
#endif // if/else __ANDROID__
        int fd = mkstemp(pipeName); 
        if (fd < 0)
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() mkstemp() error: %s\n", GetErrorString());
            return false;
        }
        else
        {
            close(fd);
            unlink(pipeName);
        }
        // pipeName is already absolute (/var/run/protoSocketXXXXXX, or the
        // Android equivalent). Open() uses an absolute name as-is. Skipping
        // a fixed 5 bytes only matched the old "/tmp/" prefix.
        if (!Open(pipeName))
        {
            PLOG(PL_ERROR, "ProtoPipe::Connect() error opening local domain socket\n");
            return false;
        }
        
        // Try to make socket flush before closing
        if (TCP == protocol)
        {
            struct linger so_linger;
            so_linger.l_onoff = 1;
            so_linger.l_linger = 5000;
            if (setsockopt(handle, SOL_SOCKET, SO_LINGER, &so_linger, sizeof(so_linger)) < 0)
                PLOG(PL_ERROR, "ProtoPipe::Connect() setsockopt(SO_LINGER) error: %s\n", GetErrorString());
        }
        // I can't remember why we do this step ...
        if (chmod(pipeName, CLI_PERM) < 0)
        {
	        PLOG(PL_ERROR, "ProtoPipe::Connect(): chmod() error: %s\n", GetErrorString());
            Close();
	        return false;
        }
    }
    
    // Now try to connect to server 
    struct sockaddr_un serverAddr;
    memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sun_family = AF_UNIX;
    if(*theName!='/')
    {
#ifdef __ANDROID__
        strcpy(serverAddr.sun_path, "/data/local/var/run/");
#else
        strcpy(serverAddr.sun_path, "/var/run/");
#endif // if/else __ANDROID__
    }
    size_t pathMax = sizeof(serverAddr.sun_path);
    strncat(serverAddr.sun_path, theName, pathMax - strlen(serverAddr.sun_path));
#ifdef SCM_RIGHTS  // 4.3BSD Reno and later 
    size_t addrLen = sizeof(serverAddr.sun_len) + sizeof(serverAddr.sun_family) +
	              strlen(serverAddr.sun_path) + 1;
#else
    int addrLen = strlen(serverAddr.sun_path) + sizeof(serverAddr.sun_family);
#endif // SCM_RIGHTS
    // Make sure socket is "blocking" before connect attempt for "local socket
    ProtoPipe::Notifier* savedNotifier = notifier;
    if (NULL != savedNotifier) SetNotifier((ProtoPipe::Notifier*)NULL);   
    if (connect(handle, (struct sockaddr*)&serverAddr, (socklen_t)addrLen) < 0)
    {
	    PLOG(PL_DEBUG, "ProtoPipe::Connect(): connect() error: %s\n", GetErrorString());
	    Close();
        // Restore socket notification if applicable
        if (NULL != savedNotifier) SetNotifier(savedNotifier);
	    return false;
    }
    // Restore socket notification if applicable
    if (NULL != savedNotifier) SetNotifier(savedNotifier);
    state = CONNECTED;
    if (!UpdateNotification())
    {   
        PLOG(PL_ERROR, "ProtoPipe::Connect() error updating notification\n");
        Close();
        return false;
    } 
    return true;
}  // end ProtoPipe::Connect()

#endif // if/else WIN32/UNIX

bool ProtoPipe::SendTo(const char* buffer, unsigned int& numBytes, const char* dstName)
{
    if ((NULL == dstName) || ('\0' == *dstName) || !IsOpen())
    {
        PLOG(PL_ERROR, "ProtoPipe::SendTo() error: pipe not open or no destination\n");
        numBytes = 0;
        return false;
    }
#ifdef WIN32
    PLOG(PL_ERROR, "ProtoPipe::SendTo() error: named sendto not supported on WIN32\n");
    numBytes = 0;
    return false;
#else
    struct sockaddr_un dstAddr;
    memset(&dstAddr, 0, sizeof(dstAddr));
    dstAddr.sun_family = AF_UNIX;
    if ('/' != *dstName)
    {
#ifdef __ANDROID__
        strcpy(dstAddr.sun_path, "/data/local/var/run/");
#else
        strcpy(dstAddr.sun_path, "/var/run/");
#endif // if/else __ANDROID__
        strncat(dstAddr.sun_path, dstName, sizeof(dstAddr.sun_path) - strlen(dstAddr.sun_path) - 1);
    }
    else
    {
        strncpy(dstAddr.sun_path, dstName, sizeof(dstAddr.sun_path) - 1);
    }
#ifdef SCM_RIGHTS  // 4.3BSD Reno and later
    socklen_t addrLen = (socklen_t)(sizeof(dstAddr.sun_len) + sizeof(dstAddr.sun_family) +
                                    strlen(dstAddr.sun_path) + 1);
#else
    socklen_t addrLen = (socklen_t)(strlen(dstAddr.sun_path) + sizeof(dstAddr.sun_family));
#endif // SCM_RIGHTS
    ssize_t result = sendto(handle, buffer, (size_t)numBytes, 0,
                            (struct sockaddr*)&dstAddr, addrLen);
    if (result < 0)
    {
        numBytes = 0;
        switch (errno)
        {
            case EINTR:
            case EAGAIN:
                return true;
            default:
                break;
        }
        PLOG(PL_ERROR, "ProtoPipe::SendTo(%s) sendto() error: %s\n", dstName, GetErrorString());
        return false;
    }
    numBytes = (unsigned int)result;
    return true;
#endif // if/else WIN32
}  // end ProtoPipe::SendTo()

bool ProtoPipe::RecvFrom(char* buffer, unsigned int& numBytes, char* srcName, unsigned int srcNameMax)
{
    if (NULL != srcName && srcNameMax > 0)
        srcName[0] = '\0';
#ifdef WIN32
    return Recv(buffer, numBytes);
#else
    if (!IsOpen())
    {
        PLOG(PL_ERROR, "ProtoPipe::RecvFrom() error: pipe not open\n");
        numBytes = 0;
        return false;
    }
    struct sockaddr_un srcAddr;
    memset(&srcAddr, 0, sizeof(srcAddr));
    socklen_t addrLen = sizeof(srcAddr);
    ssize_t result = recvfrom(handle, buffer, (size_t)numBytes, 0,
                              (struct sockaddr*)&srcAddr, &addrLen);
    if (result < 0)
    {
        numBytes = 0;
        switch (errno)
        {
            case EINTR:
            case EAGAIN:
                return true;
            default:
                break;
        }
        PLOG(PL_ERROR, "ProtoPipe::RecvFrom() recvfrom() error: %s\n", GetErrorString());
        return false;
    }
    numBytes = (unsigned int)result;
    if (0 == result)
        OnNotify(NOTIFY_NONE);
    if ((NULL != srcName) && (srcNameMax > 0) && (AF_UNIX == srcAddr.sun_family))
    {
        // Pathname sockets: sun_path[0] != 0. Unnamed/abstract: leave srcName empty.
        if ((addrLen > (socklen_t)sizeof(srcAddr.sun_family)) && ('\0' != srcAddr.sun_path[0]))
        {
            size_t pathLen = 0;
            while ((pathLen < sizeof(srcAddr.sun_path)) && ('\0' != srcAddr.sun_path[pathLen]))
                pathLen++;
            if (pathLen >= srcNameMax)
                pathLen = srcNameMax - 1;
            memcpy(srcName, srcAddr.sun_path, pathLen);
            srcName[pathLen] = '\0';
        }
    }
    return true;
#endif // if/else WIN32
}  // end ProtoPipe::RecvFrom()
