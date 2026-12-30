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
#include "ArenaSpectator.h"
#include "ArenaSpectatorNPC.h"
#include "BattlegroundSpectator.h"
#include "Chat.h"
#include "DBCStores.h"
#include "InstanceSpectator.h"
#include "PlayerMovementMgr.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "StringFormat.h"
#include "World.h"

uint32 ARENA_TYPE_1v1 = 1;
uint32 ARENA_TYPE_3V3_SOLO = 4;

class ArenaSpectatorNPC_BG : public BGScript
{
public:
    ArenaSpectatorNPC_BG() : BGScript("ArenaSpectatorNPC_BGScript", {
        ALLBATTLEGROUNDHOOK_ON_BATTLEGROUND_CREATE,
        ALLBATTLEGROUNDHOOK_ON_BATTLEGROUND_DESTROY
    }) { }

    void OnBattlegroundCreate(Battleground* bg) {
        if (bg->isArena())
        {
            sArenaSpectatorNPC->AddBGToMap(bg);
        }
    }

    void OnBattlegroundDestroy(Battleground* bg) {
        sArenaSpectatorNPC->RemoveBGFromMap(bg);
    }
};

// Spectators are not match participants, so the core never removes them when the match ends:
// without this they would stay inside until the arena is destroyed.
class ArenaSpectatorNPC_Player : public PlayerScript
{
public:
    ArenaSpectatorNPC_Player() : PlayerScript("ArenaSpectatorNPC_PlayerScript", { PLAYERHOOK_ON_UPDATE }) { }

    void OnPlayerUpdate(Player* player, uint32 /*p_time*/) override
    {
        if (!player->IsSpectator() || player->GetMovementMgr().IsBeingTeleportedFar())
            return;

        Map* map = player->FindMap();
        if (!map || !map->IsBattleArena())
            return;

        Battleground* bg = map->ToBattlegroundMap()->GetBG();
        if (!bg || bg->GetStatus() != STATUS_WAIT_LEAVE)
            return;

        player->GetMovementMgr().TeleportToEntryPoint();
    }
};

class ArenaSpectatorNPC_Creature : public CreatureScript
{
public:
    ArenaSpectatorNPC_Creature() : CreatureScript("ArenaSpectatorNPC_Creature") {
        ARENA_TYPE_1v1 = sConfigMgr->GetOption<uint32>("NpcArenaSpectator.1v1.ArenaType", 1);
        ARENA_TYPE_3V3_SOLO = sConfigMgr->GetOption<uint32>("NpcArenaSpectator.3v3soloQ.ArenaType", 4);
    }

    bool OnGossipHello(Player *player, Creature* creature) override {
        if (!player || !creature)
            return true;

        if (!sConfigMgr->GetOption<bool>("NpcArenaSpectator.Enable", true)) {
            ChatHandler(player->GetSession()).SendSysMessage("Spectator disabled!");
            return true;
        }

        if (sConfigMgr->GetOption<bool>("NpcArenaSpectator.1v1.Enable", false)) {
            AddGossipItemFor(player, GOSSIP_ICON_BATTLE, "|TInterface\\icons\\Achievement_Arena_2v2_1:30:30:-20:0|t 1v1 (|cffff0000" + sArenaSpectatorNPC->GetMatchCount(ARENA_TYPE_1v1) + "|r in progress)", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_1v1_GAMES);
        }

        AddGossipItemFor(player, GOSSIP_ICON_BATTLE, "|TInterface\\icons\\Achievement_Arena_2v2_4:30:30:-20:0|t 2v2 (|cffff0000" + sArenaSpectatorNPC->GetMatchCount(ARENA_TYPE_2v2) + "|r in progress)", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_2V2_GAMES);
        AddGossipItemFor(player, GOSSIP_ICON_BATTLE, "|TInterface\\icons\\Achievement_Arena_3v3_4:30:30:-20:0|t 3v3 (|cffff0000" + sArenaSpectatorNPC->GetMatchCount(ARENA_TYPE_3v3) + "|r in progress)", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_3V3_GAMES);

        if (sConfigMgr->GetOption<bool>("NpcArenaSpectator.3v3soloQ.Enable", false)) {
            AddGossipItemFor(player, GOSSIP_ICON_BATTLE, "|TInterface\\icons\\Achievement_Arena_3v3_4:30:30:-20:0|t 3v3 Solo (|cffff0000" + sArenaSpectatorNPC->GetMatchCount(ARENA_TYPE_3V3_SOLO) + "|r in progress)", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_3V3SOLO_GAMES);
        }

        if (sConfigMgr->GetOption<bool>("NpcArenaSpectator.Enable5v5", true)) {
            AddGossipItemFor(player, GOSSIP_ICON_BATTLE, "|TInterface\\icons\\Achievement_Arena_5v5_4:30:30:-20:0|t 5v5 (|cffff0000" + sArenaSpectatorNPC->GetMatchCount(ARENA_TYPE_5v5) + "|r in progress)", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_5V5_GAMES);
        }

        if (sBattlegroundSpectator->IsEnabled())
            AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
                Acore::StringFormat("|TInterface\\icons\\Achievement_BG_masterofallBGs:30:30:-20:0|t Battleground "
                    "(|cffff0000{}|r in progress)", sBattlegroundSpectator->GetMatches().size()),
                NPC_SPECTATOR_SENDER_BG_TYPES, 0);

        for (InstanceSpectatorKind kind : { INSTANCE_SPECTATOR_DUNGEON, INSTANCE_SPECTATOR_RAID })
            if (sInstanceSpectator->IsEnabled(kind))
                AddGossipItemFor(player, GOSSIP_ICON_BATTLE,
                    Acore::StringFormat("|TInterface\\icons\\{}:30:30:-20:0|t {} (|cffff0000{}|r in progress)",
                        InstanceSpectator::GetKindIcon(kind), InstanceSpectator::GetKindName(kind),
                        sInstanceSpectator->GetRunCount(kind)),
                    NPC_SPECTATOR_SENDER_PVE_MAPS, kind);

        AddGossipItemFor(player, GOSSIP_ICON_DOT, "|TInterface\\icons\\achievement_boss_cthun:30:30:-20:0|tSpectate Specific Player", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_SPECIFIC, "", 0, true);
        AddGossipItemFor(player, GOSSIP_ICON_DOT, "|TInterface\\PaperDollInfoFrame\\UI-GearManager-Undo:30:30:-20:0|tRefresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "|TInterface/ICONS/inv_misc_questionmark:30:30:-20:0|t Help", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_HELP);
        SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        return true;
    }

    bool OnGossipSelect(Player* player, Creature* creature, uint32 sender, uint32 action) override {
        if (!player || !creature)
            return true;

        ClearGossipMenuFor(player);

        switch (sender)
        {
            case NPC_SPECTATOR_SENDER_BG_TYPES:
            case NPC_SPECTATOR_SENDER_BG_MATCHES:
            case NPC_SPECTATOR_SENDER_BG_SPECTATE:
                // The option can be turned off while the menu is open
                if (!sBattlegroundSpectator->IsEnabled())
                    return OnGossipHello(player, creature);

                if (sender == NPC_SPECTATOR_SENDER_BG_SPECTATE)
                {
                    CloseGossipMenuFor(player);
                    sBattlegroundSpectator->SpectateMatch(player, action);
                    return true;
                }

                if (sender == NPC_SPECTATOR_SENDER_BG_TYPES)
                    sBattlegroundSpectator->ShowTypes(player);
                else
                    sBattlegroundSpectator->ShowMatches(player, action >> 16, action & 0xFFFF);

                SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
                return true;
            case NPC_SPECTATOR_SENDER_PVE_MAPS:
                // The options can be turned off while the menu is open
                if (!sInstanceSpectator->IsEnabled(InstanceSpectatorKind(action)))
                    return OnGossipHello(player, creature);

                sInstanceSpectator->ShowMaps(player, InstanceSpectatorKind(action));
                SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
                return true;
            case NPC_SPECTATOR_SENDER_PVE_RUNS:
            {
                MapEntry const* entry = sMapStore.LookupEntry(action >> 16);
                if (!entry || !sInstanceSpectator->IsEnabled(InstanceSpectator::GetKind(entry)))
                    return OnGossipHello(player, creature);

                sInstanceSpectator->ShowRuns(player, action >> 16, action & 0xFFFF);
                SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
                return true;
            }
            case NPC_SPECTATOR_SENDER_PVE_SPECTATE:
                if (!sInstanceSpectator->IsAnyEnabled())
                    return OnGossipHello(player, creature);

                CloseGossipMenuFor(player);
                sInstanceSpectator->SpectateRun(player, action);
                return true;
            default:
                break;
        }

        if (action == NPC_SPECTATOR_ACTION_MAIN_MENU) {
            OnGossipHello(player, creature);
        }
        // 1v1
        if (action >= NPC_SPECTATOR_ACTION_1v1_GAMES && action < NPC_SPECTATOR_ACTION_2V2_GAMES) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            AddGossipItemFor(player, 4, "Refresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_1v1_GAMES);
            sArenaSpectatorNPC->ShowPage(player, action - NPC_SPECTATOR_ACTION_1v1_GAMES, ARENA_TYPE_1v1);
            SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        }
        else if (action >= NPC_SPECTATOR_ACTION_2V2_GAMES && action < NPC_SPECTATOR_ACTION_3V3_GAMES) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            AddGossipItemFor(player, 4, "Refresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_2V2_GAMES);
            sArenaSpectatorNPC->ShowPage(player, action - NPC_SPECTATOR_ACTION_2V2_GAMES, ARENA_TYPE_2v2);
            SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        } else if (action >= NPC_SPECTATOR_ACTION_3V3_GAMES && action < NPC_SPECTATOR_ACTION_5V5_GAMES) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            AddGossipItemFor(player, 4, "Refresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_3V3_GAMES);
            sArenaSpectatorNPC->ShowPage(player, action - NPC_SPECTATOR_ACTION_3V3_GAMES, ARENA_TYPE_3v3);
            SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        }
        // 5v5
        else if (action >= NPC_SPECTATOR_ACTION_5V5_GAMES && action < NPC_SPECTATOR_ACTION_3V3SOLO_GAMES) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            AddGossipItemFor(player, 4, "Refresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_5V5_GAMES);
            sArenaSpectatorNPC->ShowPage(player, action - NPC_SPECTATOR_ACTION_5V5_GAMES, ARENA_TYPE_5v5);
            SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        }
        // 3v3 Solo
        else if (action >= NPC_SPECTATOR_ACTION_3V3SOLO_GAMES && action < NPC_SPECTATOR_ACTION_SELECTED_PLAYER) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            AddGossipItemFor(player, 4, "Refresh", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_3V3SOLO_GAMES);
            sArenaSpectatorNPC->ShowPage(player, action - NPC_SPECTATOR_ACTION_3V3SOLO_GAMES, ARENA_TYPE_3V3_SOLO);
            SendGossipMenuFor(player, DEFAULT_GOSSIP_MESSAGE, creature->GetGUID());
        }
        else if (action == NPC_SPECTATOR_ACTION_HELP) {
            AddGossipItemFor(player, 11, "< Main Menu >", GOSSIP_SENDER_MAIN, NPC_SPECTATOR_ACTION_MAIN_MENU);
            SendGossipMenuFor(player, NPC_TEXT_id_SPECTATOR, creature->GetGUID());
        } else {
            ObjectGuid guid = ObjectGuid(HighGuid::Player, action - NPC_SPECTATOR_ACTION_SELECTED_PLAYER);
            if (Player * target = ObjectAccessor::FindPlayer(guid)) {
                ChatHandler handler(player->GetSession());
                char const *pTarget = target->GetName().c_str();
                ArenaSpectator::HandleSpectatorSpectateCommand(&handler, pTarget);
            }
        }
        return true;
    }

    bool OnGossipSelectCode(Player* player, Creature* creature, uint32 sender, uint32 action, const char* code) override {
        ClearGossipMenuFor(player);

        if (sender != GOSSIP_SENDER_MAIN)
        {
            return false;
        }

        if (!code)
        {
            code = "";
        }

        if (action == NPC_SPECTATOR_ACTION_SPECIFIC) {
            const char *plrName = code;

            char playerName[50];
            strcpy(playerName, plrName);

            for (int i = 0; i < 13; i++) {
                if (!playerName[i])
                    break;
                if (i == 0 && playerName[i] > 96)
                    playerName[0] -= 32;
                else if (playerName[i] < 97)
                    playerName[i] += 32;
            }

            if (Player * target = ObjectAccessor::FindPlayerByName(playerName)) {
                ChatHandler handler(player->GetSession());
                char const *pTarget = target->GetName().c_str();
                CloseGossipMenuFor(player);
                if (!sBattlegroundSpectator->TrySpectate(player, target) &&
                    !sInstanceSpectator->TrySpectate(player, target))
                    ArenaSpectator::HandleSpectatorSpectateCommand(&handler, pTarget);

                return true;
            }
            ChatHandler(player->GetSession()).PSendSysMessage("Player is not online or does not exist.");
            OnGossipHello(player, creature);
            return false;
        }
        CloseGossipMenuFor(player);
        return true;
    }
};

void ConfigLoaderNpcSpectator::OnAfterConfigLoad(bool /*reload*/)
{
    sBattlegroundSpectator->LoadConfig();
    sInstanceSpectator->LoadConfig();
}

void AddSC_ArenaSpectatorNPC()
{
    new ConfigLoaderNpcSpectator();
    new ArenaSpectatorNPC_Creature();
    new ArenaSpectatorNPC_BG();
    new ArenaSpectatorNPC_Player();
}
