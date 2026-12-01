/*
 *  Module for AzerothCore edited by Gozzim (https://github.com/Gozzim)
 *  Original code:
 *      https://github.com/Flameshot/TrinityCore/tree/Arena-Spectator
 *      Committed by Flameshot (https://github.com/Flameshot)
 *      Copyright (C) 2008-2012 TrinityCore <http://www.trinitycore.org/>
 *      Copyright (C) 2006-2009 ScriptDev2 <https://scriptdev2.svn.sourceforge.net/>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
*/

#include "AccountMgr.h"
#include "BattlegroundSpectator.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Optional.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

class BattlegroundSpectator_Map : public AllMapScript
{
public:
    BattlegroundSpectator_Map() : AllMapScript("BattlegroundSpectator_Map", {
        ALLMAPHOOK_ON_PLAYER_LEAVE_ALL,
        ALLMAPHOOK_ON_CREATE_MAP
    }) { }

    void OnPlayerLeaveAll(Map* /*map*/, Player* player) override
    {
        // Not while only travelling: leaving the source map must not cancel the trip
        if (sBattlegroundSpectator->IsSpectating(player))
            sBattlegroundSpectator->Deactivate(player);
    }

    void OnCreateMap(Map* map) override
    {
        sBattlegroundSpectator->CreateMatchData(map);
    }
};

class BattlegroundSpectator_BG : public BGScript
{
public:
    BattlegroundSpectator_BG() : BGScript("BattlegroundSpectator_BG", {
        ALLBATTLEGROUNDHOOK_ON_BATTLEGROUND_START
    }) { }

    void OnBattlegroundStart(Battleground* bg) override
    {
        sBattlegroundSpectator->StartMatch(bg);
    }
};

class BattlegroundSpectator_Player : public PlayerScript
{
public:
    BattlegroundSpectator_Player() : PlayerScript("BattlegroundSpectator_Player", {
        PLAYERHOOK_ON_SEND_INITIAL_PACKETS_BEFORE_ADD_TO_MAP,
        PLAYERHOOK_ON_UPDATE,
        PLAYERHOOK_ON_BEFORE_LOGOUT,
        PLAYERHOOK_ON_UPDATE_ZONE,
        PLAYERHOOK_NOT_VISIBLE_GLOBALLY_FOR,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY,
        PLAYERHOOK_ON_SET_SERVER_SIDE_VISIBILITY_DETECT
    }) { }

    void OnPlayerSendInitialPacketsBeforeAddToMap(Player* player, WorldPacket& /*data*/) override
    {
        sBattlegroundSpectator->OnBeforeEnterMap(player);
    }

    void OnPlayerUpdate(Player* player, uint32 /*p_time*/) override
    {
        sBattlegroundSpectator->Update(player);
    }

    void OnPlayerBeforeLogout(Player* player) override
    {
        sBattlegroundSpectator->Logout(player);
    }

    // On arrival this runs after the core's own SetIsSpectator(false) and initial world states
    void OnPlayerUpdateZone(Player* player, uint32 /*newZone*/, uint32 /*newArea*/) override
    {
        if (!sBattlegroundSpectator->IsSpectating(player))
            return;

        sBattlegroundSpectator->ApplySpectatorState(player);
        sBattlegroundSpectator->SendWorldStates(player);
    }

    // Returning false means "visible". Keeps spectators online for their friends, except GMs who chose to be hidden.
    [[nodiscard]] bool OnPlayerNotVisibleGloballyFor(Player* player, Player const* /*u*/) override
    {
        return !(player->IsSpectator() && player->isGMVisible() && sBattlegroundSpectator->IsSpectating(player));
    }

    // No account reaches SEC_CONSOLE, so not even a GM participant sees the spectator
    void OnPlayerSetServerSideVisibility(Player* player, ServerSideVisibilityType& type, AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sBattlegroundSpectator->IsSpectating(player))
            sec = SEC_CONSOLE;
    }

    // GM detection would also reveal stealthed units to a GM spectator
    void OnPlayerSetServerSideVisibilityDetect(Player* player, ServerSideVisibilityType& type,
        AccountTypes& sec) override
    {
        if (type == SERVERSIDE_VISIBILITY_GM && sBattlegroundSpectator->IsSpectating(player))
            sec = SEC_PLAYER;
    }
};

// With no damage, a fall below the map kills the spectator through Player::KillPlayer instead of Unit::Kill, which
// would cost their team a reinforcement in Alterac Valley and Isle of Conquest
class BattlegroundSpectator_Unit : public UnitScript
{
public:
    BattlegroundSpectator_Unit() : UnitScript("BattlegroundSpectator_Unit", true, { UNITHOOK_ON_DAMAGE }) { }

    void OnDamage(Unit* /*attacker*/, Unit* victim, uint32& damage) override
    {
        Player* player = victim->ToPlayer();
        if (player && player->IsSpectator() && sBattlegroundSpectator->IsSpectating(player))
            damage = 0;
    }
};

static Player* GetSpectator(WorldSession* session)
{
    Player* player = session ? session->GetPlayer() : nullptr;
    return player && sBattlegroundSpectator->IsSpectating(player) ? player : nullptr;
}

class BattlegroundSpectator_Server : public ServerScript
{
public:
    BattlegroundSpectator_Server() : ServerScript("BattlegroundSpectator_Server", {
        SERVERHOOK_CAN_PACKET_RECEIVE,
        SERVERHOOK_ON_PACKET_SENT
    }) { }

    [[nodiscard]] bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        switch (packet.GetOpcode())
        {
            // Objects, vehicles, triggers and loot
            case CMSG_GAMEOBJ_USE:
            case CMSG_GAMEOBJ_REPORT_USE:
            case CMSG_SPELLCLICK:
            case CMSG_PLAYER_VEHICLE_ENTER:
            case CMSG_AREATRIGGER:
            case CMSG_LOOT:
            // Gossip and quests
            case CMSG_GOSSIP_HELLO:
            case CMSG_GOSSIP_SELECT_OPTION:
            case CMSG_QUESTGIVER_HELLO:
            case CMSG_QUESTGIVER_QUERY_QUEST:
            case CMSG_QUESTGIVER_ACCEPT_QUEST:
            case CMSG_QUESTGIVER_COMPLETE_QUEST:
            case CMSG_QUESTGIVER_REQUEST_REWARD:
            case CMSG_QUESTGIVER_CHOOSE_REWARD:
            // Vendors, trainers and other NPC services
            case CMSG_LIST_INVENTORY:
            case CMSG_BUY_ITEM:
            case CMSG_BUY_ITEM_IN_SLOT:
            case CMSG_SELL_ITEM:
            case CMSG_BUYBACK_ITEM:
            case CMSG_REPAIR_ITEM:
            case CMSG_TRAINER_LIST:
            case CMSG_TRAINER_BUY_SPELL:
            case CMSG_BATTLEMASTER_HELLO:
            case CMSG_SPIRIT_HEALER_ACTIVATE:
            case CMSG_AREA_SPIRIT_HEALER_QUERY:
            case CMSG_AREA_SPIRIT_HEALER_QUEUE:
            case CMSG_BANKER_ACTIVATE:
            case CMSG_BINDER_ACTIVATE:
            case MSG_LIST_STABLED_PETS:
            case MSG_TABARDVENDOR_ACTIVATE:
            case MSG_AUCTION_HELLO:
            case CMSG_PETITION_SHOWLIST:
            case CMSG_TAXIQUERYAVAILABLENODES:
            case CMSG_ENABLETAXI:
            case CMSG_ACTIVATETAXI:
            case CMSG_ACTIVATETAXIEXPRESS:
            // The core does not check that the reporter takes part in the match
            case CMSG_REPORT_PVP_AFK:
                return !GetSpectator(session);
            // The core would record desertion
            case CMSG_LEAVE_BATTLEFIELD:
            {
                Player* player = GetSpectator(session);
                if (!player)
                    return true;

                sBattlegroundSpectator->Leave(player);
                return false;
            }
            // Every opcode handled by WorldSession::HandleMovementOpcodes
            case MSG_MOVE_START_FORWARD:
            case MSG_MOVE_START_BACKWARD:
            case MSG_MOVE_STOP:
            case MSG_MOVE_START_STRAFE_LEFT:
            case MSG_MOVE_START_STRAFE_RIGHT:
            case MSG_MOVE_STOP_STRAFE:
            case MSG_MOVE_JUMP:
            case MSG_MOVE_START_TURN_LEFT:
            case MSG_MOVE_START_TURN_RIGHT:
            case MSG_MOVE_STOP_TURN:
            case MSG_MOVE_START_PITCH_UP:
            case MSG_MOVE_START_PITCH_DOWN:
            case MSG_MOVE_STOP_PITCH:
            case MSG_MOVE_SET_RUN_MODE:
            case MSG_MOVE_SET_WALK_MODE:
            case MSG_MOVE_FALL_LAND:
            case MSG_MOVE_START_SWIM:
            case MSG_MOVE_STOP_SWIM:
            case MSG_MOVE_SET_FACING:
            case MSG_MOVE_SET_PITCH:
            case MSG_MOVE_HEARTBEAT:
            case CMSG_MOVE_FALL_RESET:
            case CMSG_MOVE_SET_FLY:
            case MSG_MOVE_START_ASCEND:
            case MSG_MOVE_STOP_ASCEND:
            case CMSG_MOVE_CHNG_TRANSPORT:
            case MSG_MOVE_START_DESCEND:
            {
                Player* player = GetSpectator(session);
                return !player || !sBattlegroundSpectator->RescueFromUnderMap(player, packet);
            }
            default:
                return true;
        }
    }

    // Not CanPacketSend, which does not run for a participant without a socket
    void OnPacketSent(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_UPDATE_WORLD_STATE)
            return;

        if (Player* player = session->GetPlayer())
            sBattlegroundSpectator->RelayWorldState(player, packet);
    }
};

struct SpectCommand
{
    std::string Name;
    std::vector<std::string> Arguments;
};

// Resolves a .spect subcommand with the core's own matching, ambiguity and permission rules
static Optional<SpectCommand> ResolveSpectCommand(ChatHandler const& handler, std::string_view cmdStr)
{
    // Without arguments, a complete command would list its subcommands instead. No command name starts with "-".
    std::vector<std::string> const completed =
        Acore::ChatCommands::GetAutoCompletionsFor(handler, Acore::StringFormat("{} -", cmdStr));
    if (completed.size() != 1)
        return {};

    std::vector<std::string_view> const tokens =
        Acore::Tokenize(std::string_view(completed.front()), ' ', false);
    if (tokens.size() < 3 || tokens[0] != "spect")
        return {};

    // A hidden subcommand is returned as it was typed, so a match above does not prove permission
    std::vector<std::string> const visible = Acore::ChatCommands::GetAutoCompletionsFor(handler, "spect");
    if (std::find(visible.begin(), visible.end(), Acore::StringFormat("spect {}", tokens[1])) == visible.end())
        return {};

    SpectCommand command;
    command.Name = tokens[1];
    command.Arguments.assign(tokens.begin() + 2, tokens.end() - 1); // without the "-" added above
    return command;
}

class BattlegroundSpectator_Command : public AllCommandScript
{
public:
    BattlegroundSpectator_Command() : AllCommandScript("BattlegroundSpectator_Command", {
        ALLCOMMANDHOOK_ON_TRY_EXECUTE_COMMAND
    }) { }

    // Returning true lets the core handle the command
    [[nodiscard]] bool OnTryExecuteCommand(ChatHandler& handler, std::string_view cmdStr) override
    {
        WorldSession* session = handler.GetSession();
        Player* player = session ? session->GetPlayer() : nullptr;
        if (!player)
            return true;

        bool const isSpectating = sBattlegroundSpectator->IsSpectating(player);
        if (!isSpectating && !sBattlegroundSpectator->IsEnabled())
            return true;

        Optional<SpectCommand> const command = ResolveSpectCommand(handler, cmdStr);
        if (!command)
            return true;

        // The core skips its GM log for commands handled here. Built before the action, which can change the map.
        std::string logEntry;
        if (!AccountMgr::IsPlayerAccount(session->GetSecurity()))
            logEntry = Acore::StringFormat("Command: {} [Player: {} ({}) (Account: {}) Map: {}]", cmdStr,
                player->GetName(), player->GetGUID().ToString(), session->GetAccountId(), player->GetMapId());

        if (!Execute(player, isSpectating, *command))
            return true;

        if (!logEntry.empty())
            LOG_GM(session->GetAccountId(), "{}", logEntry);

        return false;
    }

private:
    static bool Execute(Player* player, bool isSpectating, SpectCommand const& command)
    {
        if (command.Name == "leave")
        {
            if (!isSpectating || !command.Arguments.empty())
                return false;

            sBattlegroundSpectator->Leave(player);
            return true;
        }

        if (command.Arguments.size() != 1)
            return false;

        if (command.Name == "watch")
        {
            if (!isSpectating)
                return false;

            sBattlegroundSpectator->Watch(player, ObjectAccessor::FindPlayerByName(command.Arguments.front()));
            return true;
        }

        if (command.Name == "spectate")
            return sBattlegroundSpectator->TrySpectate(player,
                ObjectAccessor::FindPlayerByName(command.Arguments.front()));

        return false;
    }
};

void AddSC_BattlegroundSpectator()
{
    new BattlegroundSpectator_Map();
    new BattlegroundSpectator_BG();
    new BattlegroundSpectator_Player();
    new BattlegroundSpectator_Unit();
    new BattlegroundSpectator_Server();
    new BattlegroundSpectator_Command();
}
