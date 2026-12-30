#pragma once
namespace kh2coop {
void SharedProgressInit(bool host);
void SharedProgressSetRole(bool host); // the role changed (title screen only): store it, reset the ledger
void SharedProgressOnHostRestart();    // the host's game is a new one: its session and reward numbers start again
void SharedProgressFrame();
void SharedProgressInactive();
void SharedProgressOnPacket(const char*, int);
void SharedProgressBeforeTransition();
// Only called by the existing DEBUG=1, loopback-only diagnostic channel.
void SharedProgressDebug(int operation, int value);
}
