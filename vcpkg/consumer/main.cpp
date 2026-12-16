//
//  main.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The whole of ts-moveables, from the package vcpkg installed, with snicholls-core from the family registry.
//
#include <ts_moveables.hpp>

int main()
{
    snicholls::mpmc_queue<int> q{8};
    q.push_wait(41);
    return q.pop_wait() == 41 ? 0 : 1;
}
