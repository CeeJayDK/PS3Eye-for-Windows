// The modes that programs are offered, the same through DirectShow (filter.cpp) and Media Foundation (mfsource.cpp).
#pragma once

struct Mode { int w, fps, h = w * 3 / 4; };  // w: for Camera::start and Processor::showColumns
static const Mode kModes[] = {  // first one is the default
    {640, 60}, {640, 75}, {640, 50}, {640, 40}, {640, 30}, {640, 15},
    {320, 187}, {320, 150}, {320, 125}, {320, 100}, {320, 93}, {320, 75}, {320, 60}, {320, 30}, {640, 90}, {640, 33}, {320, 225},
    {640, 120}, {640, 100}, {320, 375}, {320, 300}, {320, 250},
    // 16:9, the middle of the same picture: the sensor is no faster with fewer rows, but it is ready 60 of its 510 rows earlier.
    {640, 60, 360}, {640, 75, 360}, {640, 50, 360}, {640, 30, 360}, {640, 90, 360}, {640, 100, 360}, {640, 120, 360},
    // 16:10 (30 December). New modes go at the end: programs remember a mode by its place in the list.
    {640, 60, 400}, {640, 75, 400}, {640, 50, 400}, {640, 30, 400}, {640, 90, 400}, {640, 100, 400}, {640, 120, 400},
    // The fastest at this size, and faster still with 32 columns less on either side: 4:3 and 16:9 (31 December).
    {640, 135}, {576, 150}, {576, 150, 324},
    // The whole width as fast, compressed by the camera (Camera::squeezed).
    {640, 150}, {640, 150, 400}, {640, 150, 360}};
