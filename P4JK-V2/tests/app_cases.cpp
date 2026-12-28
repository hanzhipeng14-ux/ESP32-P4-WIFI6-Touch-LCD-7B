// Host-only test body for check_app.py --emit. Never linked into firmware.
#ifdef NDEBUG
#error Assertions required for lifecycle tests
#endif
#include <cassert>
#include <cstring>

namespace app = v2::app;
struct Client {
    v2::Lease first{}, second{};
    int stops = 0, attempts = 0, released = 0;
    bool start_error = false, stop_error = false, release_error = false, busy = false;
};

static esp_err_t release_first(void *p)
{
    auto &c = *static_cast<Client *>(p);
    assert(!c.second.handle);
    ++c.attempts;
    return c.release_error ? ESP_FAIL : ESP_OK;
}

static esp_err_t release_second(void *p)
{
    ++static_cast<Client *>(p)->released;
    return ESP_OK;
}

static esp_err_t begin_client(app::Id id, void *p)
{
    auto &c = *static_cast<Client *>(p);
    assert(app::track(id, c.first, p, release_first, 10) == ESP_OK);
    assert(app::track(id, c.first, p, release_first, 10) == ESP_ERR_INVALID_STATE);
    assert(app::track(id, c.second, p, release_second, 20) == ESP_OK);
    return c.start_error ? ESP_ERR_INVALID_ARG : ESP_OK;
}

static esp_err_t change_mode(app::Id id, void *p)
{
    assert(app::end(id) == ESP_ERR_INVALID_STATE);
    return static_cast<Client *>(p)->busy ? ESP_FAIL : ESP_OK;
}

static esp_err_t stop_client(app::Id id, void *p)
{
    auto &c = *static_cast<Client *>(p);
    ++c.stops;
    assert(app::resume(id) == ESP_ERR_INVALID_STATE);
    assert(app::end(id) == ESP_OK);
    return c.stop_error ? ESP_FAIL : ESP_OK;
}

static app::Definition definition(Client &c)
{
    return {"fixture", &c, begin_client, change_mode, change_mode, stop_client};
}

int main()
{
    app::Info info{}, one[1]{};
    app::Id id = 0, other = 0;
    Client c;
    assert(app::list(nullptr, 0) == 0 && app::end(0) == ESP_ERR_NOT_FOUND);
    assert(app::start(definition(c), id) == ESP_OK && id);
    assert(app::foreground() == id);
    assert(app::start(definition(c), other) == ESP_ERR_INVALID_STATE && !other);
    assert(app::query(id, info) && info.state == app::State::Foreground);
    assert(info.count == 2 && info.bytes == 30 && !std::strcmp(info.name,"fixture"));
    c.busy = true;
    assert(app::suspend(id) == ESP_FAIL);
    assert(app::query(id, info) && info.state == app::State::Foreground);
    c.busy = false;
    assert(app::suspend(id) == ESP_OK);
    assert(!app::foreground());
    assert(app::query(id, info) && info.state == app::State::Suspended);
    assert(app::resume(id) == ESP_OK);
    assert(app::end(id) == ESP_OK && app::end(id) == ESP_OK);
    assert(!app::query(id, info) && c.stops == 1 && c.released == 1 && c.attempts == 1);

    Client failed;
    failed.start_error = true;
    assert(app::start(definition(failed), other) == ESP_ERR_INVALID_ARG && other > id);
    assert(!app::query(other, info) && !failed.first.handle && !failed.second.handle);
    failed.release_error = true;
    const auto retired = other;
    assert(app::start(definition(failed), other) == ESP_ERR_INVALID_ARG && other > retired);
    assert(app::query(other, info) && info.state == app::State::CleanupFailed);
    assert(info.count == 1 && info.bytes == 10 && info.cleanup_error == ESP_FAIL);
    assert(app::resume(other) == ESP_ERR_INVALID_STATE);
    failed.release_error = false;
    assert(app::end(other) == ESP_OK && failed.stops == 2 && failed.released == 2);

    Client retry;
    assert(app::start(definition(retry), other) == ESP_OK);
    retry.release_error = true;
    assert(app::end(other) == ESP_FAIL);
    assert(app::list(one,1) == 1 && one[0].state == app::State::CleanupFailed);
    assert(one[0].id == other && one[0].bytes == 10 && one[0].count == 1);
    retry.release_error = false;
    assert(app::end(other) == ESP_OK);
    assert(retry.stops == 1 && retry.released == 1 && retry.attempts == 2);

    Client clients[app::capacity+1]{};
    app::Id ids[app::capacity]{};
    for (size_t i = 0; i < app::capacity; ++i) {
        assert(app::start(definition(clients[i]), ids[i]) == ESP_OK);
        assert(ids[i] > (i ? ids[i-1] : other));
        if (i) assert(app::resume(ids[0]) == ESP_ERR_INVALID_STATE);
        assert(app::suspend(ids[i]) == ESP_OK);
    }
    assert(app::list(one,1) == app::capacity && one[0].id == ids[0]);
    clients[0].stop_error = true;
    assert(app::end(ids[0]) == ESP_FAIL && clients[0].released == 0);
    assert(app::start(definition(clients[app::capacity]), other) == ESP_ERR_NO_MEM && !other);
    clients[0].stop_error = false;
    assert(app::end(ids[0]) == ESP_OK && clients[0].stops == 2);
    assert(app::start(definition(clients[app::capacity]), other) == ESP_OK);
    assert(other > ids[app::capacity-1] && app::end(ids[0]) == ESP_OK);
    assert(app::query(other,info) && info.count == 2);
    v2::taskmgr::BatchCleanup batch{};
    batch.collect(false);
    assert(batch.total == 4 && batch.ids[0] == other && batch.ids[3] == ids[1]);
    clients[3].stop_error = true;
    clients[2].release_error = true;
    while (batch.next < batch.total) batch.record(app::end(batch.ids[batch.next]));
    assert(batch.failed == 2 && batch.first_failed == ids[3] && batch.error == ESP_FAIL);
    assert(!app::query(ids[1],info) && !app::query(other,info));
    assert(app::query(ids[3],info) && info.count == 2);
    assert(app::query(ids[2],info) && info.count == 1);
    assert(app::start(definition(clients[0]),other) == ESP_OK);
    batch.collect(true);
    assert(batch.total == 2 && batch.ids[0] == ids[3] && batch.ids[1] == ids[2]);
    clients[3].stop_error = clients[2].release_error = false;
    while (batch.next < batch.total) batch.record(app::end(batch.ids[batch.next]));
    assert(!batch.failed && clients[2].stops == 1 && clients[2].released == 1);
    assert(clients[3].stops == 2 && app::foreground() == other);
    batch.collect(true);
    assert(batch.total == 0);
    assert(app::end(other) == ESP_OK && app::list(nullptr,0) == 0);
}
