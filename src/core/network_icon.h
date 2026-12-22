// Windows' own network icon read inside Explorer (winzee/network_icon.h: in
// winzee_shell's own process the class gave the wrong one), and sent to the
// shell (IpcNetworkIcon) on each change and after each Welcome. Link thread.
#pragma once

namespace winzee::network_icon {

// Reads it and watches for changes. On the link thread, after its window
// exists (changes come to it as `msg`).
void Start(unsigned msg);
// The link window got `msg`: read it again and send it. False when the send
// did not reach the shell (to be sent again).
bool OnChanged();
// Sent as it is now (a shell that just said Hello). False: did not reach it.
bool Send();
// Whether it is read here (the class was there at Start): the Welcome says
// so (IpcWelcome::networkIcon), and the shell then reads none of its own.
bool Available();

} // namespace winzee::network_icon
