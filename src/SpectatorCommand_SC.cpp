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
#include "InstanceSpectator.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Optional.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Tokenize.h"
#include "WorldSession.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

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

class NpcSpectator_Command : public AllCommandScript
{
public:
    NpcSpectator_Command() : AllCommandScript("NpcSpectator_Command", {
        ALLCOMMANDHOOK_ON_TRY_EXECUTE_COMMAND
    }) { }

    // Returning true lets the core handle the command
    [[nodiscard]] bool OnTryExecuteCommand(ChatHandler& handler, std::string_view cmdStr) override
    {
        WorldSession* session = handler.GetSession();
        Player* player = session ? session->GetPlayer() : nullptr;
        if (!player)
            return true;

        bool const isSpectating = sBattlegroundSpectator->IsSpectating(player) ||
            sInstanceSpectator->IsSpectating(player);
        if (!isSpectating && !sBattlegroundSpectator->IsEnabled() && !sInstanceSpectator->IsAnyEnabled())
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

            if (sInstanceSpectator->IsSpectating(player))
                sInstanceSpectator->Leave(player);
            else
                sBattlegroundSpectator->Leave(player);

            return true;
        }

        if (command.Arguments.size() != 1)
            return false;

        if (command.Name == "watch")
        {
            if (!isSpectating)
                return false;

            Player* target = ObjectAccessor::FindPlayerByName(command.Arguments.front());
            if (sInstanceSpectator->IsSpectating(player))
                sInstanceSpectator->Watch(player, target);
            else
                sBattlegroundSpectator->Watch(player, target);

            return true;
        }

        if (command.Name == "spectate")
        {
            Player* target = ObjectAccessor::FindPlayerByName(command.Arguments.front());
            return sBattlegroundSpectator->TrySpectate(player, target) ||
                sInstanceSpectator->TrySpectate(player, target);
        }

        return false;
    }
};

void AddSC_SpectatorCommand()
{
    new NpcSpectator_Command();
}
