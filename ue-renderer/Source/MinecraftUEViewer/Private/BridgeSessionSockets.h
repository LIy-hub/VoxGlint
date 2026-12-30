#pragma once
#include "CoreMinimal.h"
#include "Sockets.h"
#include "IPAddress.h"
#include "SocketSubsystem.h"

// Socket owner for the two distinct lifetimes: listener (Actor) and accepted
// connection (session). UE calls remain synchronous and teardown explicit at
// their original sites.
class FBridgeSessionSockets
{
public:
    FBridgeSessionSockets() = default;
    FBridgeSessionSockets(const FBridgeSessionSockets&) = delete;
    FBridgeSessionSockets& operator=(const FBridgeSessionSockets&) = delete;
    // EndPlay is the original explicit teardown boundary. Avoid new UObject GC
    // destructor-thread socket operations; owner is non-copyable.
    ~FBridgeSessionSockets() = default;

    template<class OnError>
    bool OpenLoopback(int32 LocalPort, const TCHAR* Description, OnError&& ReportError)
    {
        check(!Listener);
        ISocketSubsystem* Sockets = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
        const TSharedRef<FInternetAddr> Address = Sockets->CreateInternetAddr();
        bool bValid = false;
        Address->SetIp(TEXT("127.0.0.1"), bValid);
        Address->SetPort(LocalPort);
        Listener = Sockets->CreateSocket(NAME_Stream, Description, FNetworkProtocolTypes::IPv4);
        if (!bValid || !Listener || !Listener->SetNonBlocking(true) || !Listener->Bind(*Address) || !Listener->Listen(2))
        {
            ReportError(int32(Sockets->GetLastErrorCode()));
            CloseListener();
        }
        return Listener != nullptr;
    }
    bool HasListener() const { return Listener != nullptr; }
    bool HasClient() const { return Client != nullptr; }
    void GetListenerAddress(FInternetAddr& Address) const { Listener->GetAddress(Address); }
    bool TryAccept()
    {
        bool bPending = false;
        if (Listener && !Client && Listener->HasPendingConnection(bPending) && bPending)
        {
            Client = Listener->Accept(TEXT("Minecraft Bridge Client"));
            return Client != nullptr;
        }
        return false;
    }
    bool SetNonBlocking() { return Client->SetNonBlocking(true); }
    void SetNoDelay() { Client->SetNoDelay(true); }
    template<class WaitCondition>
    bool Wait(WaitCondition Condition, FTimespan Time) { return Client->Wait(Condition, Time); }
    bool Recv(uint8* Data, int32 Size, int32& Count) { return Client->Recv(Data, Size, Count); }
    bool Send(const uint8* Data, int32 Size, int32& Count) { return Client->Send(Data, Size, Count); }
    bool ShutdownWrite() { return Client->Shutdown(ESocketShutdownMode::Write); }
    void CloseClient() { Close(Client); }
    void CloseListener() { Close(Listener); }
private:
    static void Close(FSocket*& Socket)
    {
        if (Socket)
        {
            Socket->Close();
            ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
            Socket = nullptr;
        }
    }
    FSocket* Listener=nullptr;
    FSocket* Client=nullptr;
};
