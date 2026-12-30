#pragma once
#include "BridgeWire.h"
#include "BridgePresentationOwner.h"
namespace BridgePresentation
{
    using FWindowHandoff=TPresentationOwner<uint8(BridgeWire::EMessage::RuntimePresentation),uint8(BridgeWire::EPresentationCommand::Released)>;
    static_assert(FWindowHandoff::ReplyBytes==5+BridgeWire::RuntimePresentationBytes);
}
