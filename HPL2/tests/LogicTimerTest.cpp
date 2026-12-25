#include "system/LogicTimer.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

static double gTime = 0;
static double Clock() { return gTime; }
static void Check(bool ok, const char* message)
{
    if(!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static int Frame(hpl::cLogicTimer& timer)
{
    int steps = 0;
    while(timer.WantUpdate())
    {
        Check(std::fabs(timer.GetStepSize() - 1.0f/60.0f) < 1e-8f, "fixed 60 Hz step");
        ++steps;
    }
    timer.EndUpdateLoop();
    return steps;
}

int main()
{
    const int rates[] = { 30, 60, 120, 144, 240, 1000, 4000 };
    for(int fps : rates)
    {
        gTime = 0;
        hpl::cLogicTimer timer(60, 0, Clock);
        int steps = 0;
        for(int frame = 1; frame <= fps * 10; ++frame)
        {
            gTime = frame * 1000.0 / fps;
            steps += Frame(timer);
        }
        Check(steps == 600, "render rate must not change simulation tick count");
        std::printf("%d FPS: %d fixed updates in ten seconds\n", fps, steps);
    }

    gTime = 0;
    hpl::cLogicTimer timer(60, 0, Clock);
    const double step = 1000.0 / 60.0;
    Check(timer.GetUpdatesPerSec() == 60, "reported tick rate");
    Check(Frame(timer) == 0, "no elapsed time means no update");
    gTime = step - 0.1;
    Check(Frame(timer) == 0, "wait for a complete timestep");
    gTime += 0.1;
    Check(timer.WantUpdate(), "first complete timestep");
    gTime += 50;
    Check(!timer.WantUpdate(), "a slow update cannot extend its own batch");
    timer.EndUpdateLoop();
    Check(Frame(timer) == 3, "the next batch accounts for the slow update");

    gTime = 0;
    timer.Reset();
    int jitterSteps = 0;
    const double durations[] = { 1.3, 2.7, 19.0, 4.0, 33.0, 7.0, 8.0, 25.0 };
    for(int repeat=0; repeat<10; ++repeat)
        for(double duration : durations) { gTime += duration; jitterSteps += Frame(timer); }
    Check(jitterSteps == 60, "irregular frame durations conserve simulation time");

    const double stalls[] = { 150.0, 1000.0 };
    for(double stall : stalls)
    {
        gTime = 0;
        timer.Reset();
        gTime += stall;
        Check(Frame(timer) == 6, "stall catch-up is bounded");
        Check(Frame(timer) == 0, "overdue full ticks are dropped after a stall");
    }
    gTime += 12.5 * step;
    Check(Frame(timer) == 6, "fractional stall reaches the limit");
    gTime += 0.45 * step;
    Check(Frame(timer) == 0, "only a partial step remains");
    gTime += 0.05 * step;
    Check(Frame(timer) == 1, "the fractional step survives an overload");
    gTime += 5000;
    timer.Reset();
    Check(Frame(timer) == 0, "reset discards elapsed loading time");

    timer.SetSpeedMul(4);
    gTime += 25;
    Check(Frame(timer) == 6, "fast forward schedules more unchanged fixed steps");
    timer.SetSpeedMul(0);
    gTime += 5000;
    Check(Frame(timer) == 0, "zero speed freezes safely");
    timer.SetSpeedMul(1);
    gTime += 1000.0/60.0;
    Check(Frame(timer) == 1, "resume does not catch up frozen time");
    timer.SetSpeedMul(0.5f);
    gTime += 1000.0/30.0;
    Check(Frame(timer) == 1, "slow motion retains the fixed integration step");
    gTime += step;
    timer.SetSpeedMul(1);
    Check(Frame(timer) == 0, "elapsed time before a speed change uses the old speed");
    gTime += step * 0.5;
    Check(timer.WantUpdate(), "partial steps carry across a speed change");
    gTime += 25;
    timer.SetSpeedMul(2);
    Check(!timer.WantUpdate(), "changing speed during an update cannot extend its batch");
    timer.EndUpdateLoop();
    Check(Frame(timer) == 3, "the next batch uses the new speed");
    timer.SetSpeedMul(1);
    timer.SetMaxUpdates(0);
    gTime += 100;
    Check(Frame(timer) == 1, "invalid catch-up count remains usable");
    std::puts("Logic timer checks passed.");
}
