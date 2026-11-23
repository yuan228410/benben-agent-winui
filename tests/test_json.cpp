#include "core/json.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

int main() {
    using core::Json;

    {
        const Json value = Json::parse(
            R"({"name":"benben","count":3,"ratio":0.25,"ok":true,"none":null,)"
            R"("list":[1,2,"x"],"nested":{"deep":"\u4e2d\u6587"}})");
        assert(value.isObject());
        assert(value.find("name") != nullptr);
        assert(value.find("name")->string() == "benben");
        assert(value.find("count")->integer() == 3);
        assert(std::fabs(value.find("ratio")->number() - 0.25) < 1e-12);
        assert(value.find("ok")->boolean(false));
        assert(value.find("none")->isNull());
        assert(value.find("list")->size() == 3);
        assert(value.find("list")->array()[2].string() == "x");
        assert(value.find("nested")->find("deep")->string() == "\xE4\xB8\xAD\xE6\x96\x87");

        const std::string dumped = value.dump();
        std::string error;
        const Json round = Json::parse(dumped, &error);
        assert(error.empty());
        assert(round.dump() == dumped);
    }

    {
        std::string error;
        const Json bad = Json::parse("{\"a\":1", &error);
        assert(!error.empty());
        assert(bad.isNull());
    }

    {
        Json root = Json::makeObject();
        root.set("version", Json(1));
        root["ui"]["close_behavior"] = Json("tray");
        assert(root.dump(2).find("\"close_behavior\": \"tray\"") != std::string::npos);
    }

    {
        const Json text = Json::parse("\"line\\n\\\"quoted\\\"\"");
        assert(text.string() == "line\n\"quoted\"");
        assert(Json::parse(text.dump()).string() == text.string());
    }

    std::cout << "json tests passed\n";
    return 0;
}
