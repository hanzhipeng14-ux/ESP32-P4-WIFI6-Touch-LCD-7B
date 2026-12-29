#include "SensorManager.hpp"
#include <cassert>

int main()
{
    using namespace v2::sensors;
    Snapshot copy{};
    Binding old{}, next{};
    auto cfg=local[cabin-1];
    assert(read(cabin,0,copy) && copy.state==State::Disabled);
    assert(bind(cabin,cfg,old) && due(old,0));
    assert(!bind(7,cfg,next));
    Values sample{};
    sample.temperature_c=22;
    assert(!publish(old,0,Lux,sample));
    assert(publish(old,0,Temperature,sample));
    assert(!due(old,4999) && due(old,5000));
    assert(read(cabin,14999,copy) && copy.values.temperature_c==22);
    assert(read(cabin,15000,copy) && copy.state==State::Stale && !copy.valid);
    assert(fail(old,15001,State::Offline));
    assert(read(cabin,15002,copy) && copy.errors==1 && !copy.valid);
    assert(!publish(old,15000,Temperature,sample));
    assert(publish(old,20001,Temperature,sample));
    assert(stop(old));
    cfg.source.node=1;
    assert(bind(cabin,cfg,next));
    assert(!publish(old,21000,Temperature,sample) && !stop(old));
    assert(read(cabin,21000,copy) && copy.state==State::Waiting && !copy.valid);
    assert(publish(next,22000,Temperature,sample));
    assert(read(cabin,22001,copy) && copy.config.source.node==1 && copy.valid==Temperature);
    assert(stop(next));
}
