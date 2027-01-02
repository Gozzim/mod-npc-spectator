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

#include "SpectatorCommon.h"
#include "AreaDefines.h"
#include "ArenaSpectator.h"
#include "Chat.h"
#include "LFGMgr.h"
#include "Map.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerMovementMgr.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <string>
#include <vector>

void AddSpectatorDetection(Player* player, int32 value)
{
    for (uint8 i = 0; i < TOTAL_STEALTH_TYPES; ++i)
        player->m_stealthDetect.AddValue(StealthType(i), value);

    for (uint8 i = 0; i < TOTAL_INVISIBILITY_TYPES; ++i)
        if (i != INVISIBILITY_DRUNK)
            player->m_invisibilityDetect.AddValue(InvisibilityType(i), value);
}

void HideSpectator(Player* player)
{
    player->SetServerSideVisibility(SERVERSIDE_VISIBILITY_GM, SEC_PLAYER);
    player->SetServerSideVisibilityDetect(SERVERSIDE_VISIBILITY_GM, SEC_PLAYER);

    AddSpectatorDetection(player, SpectatorDetectionPenalty);

    // Stealthed units closer than the combat reach are visible whatever the detection values are
    player->SetFloatValue(UNIT_FIELD_COMBATREACH, 0.0f);
}

void RevealSpectator(Player* player)
{
    // The player may have changed their GM modes while spectating, so use the current ones
    AccountTypes const security = player->GetSession()->GetSecurity();
    player->SetServerSideVisibility(SERVERSIDE_VISIBILITY_GM, player->isGMVisible() ? SEC_PLAYER : security);
    player->SetServerSideVisibilityDetect(SERVERSIDE_VISIBILITY_GM, player->IsGameMaster() ? security : SEC_PLAYER);

    AddSpectatorDetection(player, -SpectatorDetectionPenalty);

    // Restores the combat reach. SetIsSpectator(false) is left to the core, which calls it on arrival: calling it
    // here could briefly lift the restrictions.
    player->SetObjectScale(player->GetObjectScale());
}

void SwitchSpectatorView(Player* player, Player* target)
{
    if (WorldObject* viewpoint = player->GetViewpoint())
        if (Unit* watched = viewpoint->ToUnit())
        {
            ObjectGuid const watchedGuid = watched->GetGUID();
            watched->RemoveAurasByType(SPELL_AURA_BIND_SIGHT, player->GetGUID());
            player->RemoveAurasDueToSpell(SPECTATOR_SPELL_BINDSIGHT, player->GetGUID(), (1 << EFFECT_1));

            // Watching the same participant again returns to the spectator's own view
            if (watchedGuid == target->GetGUID())
                return;
        }

    if (player->GetGuidValue(PLAYER_FARSIGHT) || player->m_seer != player)
        return;

    if (player->HaveAtClient(target))
        player->CastSpell(target, SPECTATOR_SPELL_BINDSIGHT, true);
}

static std::vector<std::string> GetSpectatorRestrictions(Player* player)
{
    std::vector<std::string> errors;

    if (player->GetMovementMgr().IsBeingTeleported() || !player->IsInWorld())
        errors.push_back("Can't use while being teleported.");

    if (!player->FindMap() || player->FindMap()->Instanceable())
        errors.push_back("Can't use while in instance, bg or arena.");

    if (player->GetVehicle())
        errors.push_back("Can't be on a vehicle.");

    if (player->IsInCombat())
        errors.push_back("Can't be in combat.");

    if (player->IsUsingLfg())
        errors.push_back("Can't spectate while using LFG system.");

    if (player->InBattlegroundQueue())
        errors.push_back("Can't be queued for arena or bg.");

    if (player->GetGroup())
        errors.push_back("Can't be in a group.");

    if (player->HasUnitState(UNIT_STATE_ISOLATED))
        errors.push_back("Can't be isolated.");

    if (player->m_mover != player)
        errors.push_back("You must control yourself.");

    if (player->IsInFlight())
        errors.push_back("Can't be in flight.");

    if (player->IsMounted())
        errors.push_back("Dismount before spectating.");

    if (!player->IsAlive())
        errors.push_back("Must be alive.");

    if (!player->m_Controlled.empty())
        errors.push_back("Can't be controlling creatures.");

    for (auto const& itr : *player->GetVisibleAuras())
    {
        Aura* aura = itr.second->GetBase();
        if (!aura || itr.second->IsPositive() || aura->IsPermanent() || aura->GetDuration() >= HOUR * IN_MILLISECONDS)
            continue;

        switch (aura->GetSpellInfo()->Id)
        {
            case lfg::LFG_SPELL_DUNGEON_DESERTER:
            case lfg::LFG_SPELL_DUNGEON_COOLDOWN:
            case SPECTATOR_EXEMPT_AURA_BG_DESERTER:
            case SPECTATOR_EXEMPT_AURA_SATED:
            case SPECTATOR_EXEMPT_AURA_EXHAUSTION:
            case SPECTATOR_EXEMPT_AURA_FORBEARANCE:
            case SPECTATOR_EXEMPT_AURA_RESURRECTION_SICKNESS:
            case SPECTATOR_EXEMPT_AURA_TRICKED_OR_TREATED:
                continue;
            default:
                break;
        }

        errors.push_back("Can't have negative auras.");
        break;
    }

    return errors;
}

void SetSpectatorFlags(Player* player)
{
    if (!player->IsSpectator())
        player->SetIsSpectator(true);

    player->SetFloatValue(UNIT_FIELD_COMBATREACH, 0.0f);
}

bool CheckDeathKnightQuestline(Player* player)
{
    if (!player->IsClass(CLASS_DEATH_KNIGHT, CLASS_CONTEXT_TELEPORT) || player->GetMapId() != MAP_EBON_HOLD)
        return true;

    ChatHandler(player->GetSession()).SendSysMessage("Death Knights can't spectate before finishing questline.");
    return false;
}

bool CheckSpectatorRestrictions(Player* player)
{
    std::vector<std::string> const errors = GetSpectatorRestrictions(player);
    if (errors.empty())
        return true;

    ChatHandler handler(player->GetSession());
    handler.SendSysMessage("To spectate, please fix the following:");
    for (std::string const& error : errors)
        handler.PSendSysMessage("- {}", error);

    return false;
}

bool IsMovingBelowMap(Player* player, WorldPacket const& packet)
{
    if (player->GetMovementMgr().IsBeingTeleported())
        return false;

    // A copy, because the core still needs the original's read position
    WorldPacket data(packet);

    ObjectGuid guid;
    data >> guid.ReadAsPacked();
    if (guid != player->GetGUID())
        return false;

    MovementInfo movementInfo;
    movementInfo.guid = guid;
    player->GetSession()->ReadMovementInfo(data, &movementInfo);

    Position const& position = movementInfo.pos;
    if (!position.IsPositionValid())
        return false;

    // The test after which WorldSession::HandleMoverRelocation kills the player
    return position.GetPositionZ() < player->GetMap()->GetMinHeight(position.GetPositionX(), position.GetPositionY());
}

bool IsSpectatorInteractionOpcode(uint16 opcode)
{
    switch (opcode)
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
            return true;
        default:
            return false;
    }
}

bool IsSpectatorMovementOpcode(uint16 opcode)
{
    switch (opcode)
    {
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
            return true;
        default:
            return false;
    }
}
