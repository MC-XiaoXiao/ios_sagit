// SPDX-License-Identifier: BSD-2-Clause
#pragma once

namespace NativeDesktopFlow {
enum class State {Unavailable,Passcode,Locked,Application,Desktop};
constexpr unsigned MaxProbes=10;
// An empty SBS frontmost identifier is also returned while Settings is visible
// on 22H374. It is missing evidence, never positive Home confirmation.
constexpr State classify(bool lockValid,bool locked,bool passcode,
                         bool frontValid,bool frontHasIdentifier) {
    if(!lockValid)return State::Unavailable;
    if(locked)return passcode?State::Passcode:State::Locked;
    return frontValid && frontHasIdentifier?State::Application:State::Unavailable;
}
// Observe before acting. A transient MIG failure repeats only the query. The
// next Home needs a fresh, valid locked/app state; a failed pulse is never
// replayed. After the second release, only confirmation queries remain.
template<class Observe,class Pulse,class Pause>
bool enter(const Observe &observe,const Pulse &pulse,const Pause &pause) {
    for(unsigned issued=0;issued<=2;++issued) {
        State state=State::Unavailable;
        for(unsigned probe=0;probe<MaxProbes;++probe) {
            state=observe(issued,probe);
            if(state==State::Desktop)return true;
            if(state==State::Passcode)return false;
            if(state!=State::Unavailable && issued<2)break;
            if(probe+1<MaxProbes)pause(false);
        }
        if(issued==2 || state==State::Unavailable || !pulse(issued))return false;
        pause(true);
    }
    return false;
}
}
