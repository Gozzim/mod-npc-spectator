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

#ifndef _SpectatorCommon_H_
#define _SpectatorCommon_H_

#include "Define.h"

class Player;
class WorldPacket;

// Negative auras that do not stop a player from spectating, as in ArenaSpectator.cpp
enum SpectatorExemptAuras
{
    SPECTATOR_EXEMPT_AURA_RESURRECTION_SICKNESS = 15007,
    SPECTATOR_EXEMPT_AURA_TRICKED_OR_TREATED    = 24755,
    SPECTATOR_EXEMPT_AURA_FORBEARANCE           = 25771,
    SPECTATOR_EXEMPT_AURA_BG_DESERTER           = 26013,
    SPECTATOR_EXEMPT_AURA_EXHAUSTION            = 57723,
    SPECTATOR_EXEMPT_AURA_SATED                 = 57724
};

constexpr int32 SpectatorDetectionPenalty = -1000000;

// Added rather than set, because auras also add to these values. The core sets the drunk value, which would discard
// the penalty and make removing it wrong.
void AddSpectatorDetection(Player* player, int32 value);

// Hides the player and stops them detecting stealth. The caller marks them as spectating first, so that the
// visibility hooks override the values set here.
void HideSpectator(Player* player);

// Undoes HideSpectator. The caller marks them as no longer spectating first.
void RevealSpectator(Player* player);

// Watches the target, or returns to the spectator's own view when they already watch it. The caller checks the target.
void SwitchSpectatorView(Player* player, Player* target);

// Sets the core's spectator flag and removes the combat reach. Every scale change restores the combat reach,
// including the one caused by the spectator model, so this runs again on each update.
void SetSpectatorFlags(Player* player);

// Both return false, after telling the player why, when they cannot start spectating
bool CheckDeathKnightQuestline(Player* player);
// Same checks, order and messages as ArenaSpectator::HandleSpectatorSpectateCommand
bool CheckSpectatorRestrictions(Player* player);

// True when the movement packet takes the player below the height at which the core kills them
bool IsMovingBelowMap(Player* player, WorldPacket const& packet);

// Opcodes a spectator must not send
bool IsSpectatorInteractionOpcode(uint16 opcode);

// Every opcode handled by WorldSession::HandleMovementOpcodes
bool IsSpectatorMovementOpcode(uint16 opcode);

#endif
