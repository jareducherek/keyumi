// Where runs go and boards come from.
//
// The local run log is the first service, and the only one so far. An online
// board would be another beside it, and slow: it would send a run with its
// replay (written with its ruleset inline, so it plays alone), and the server
// would play the replay headless, as keyumi_verify does, and take the time
// only if the replay reaches it under the board's rules. A board's page would
// then show its table as one more filter, when it arrives. The local log is
// always written first, whatever any other service does with the run.

#pragma once

#include <string>
#include <vector>

#include "run_log.hpp"

namespace keyumi::client {

class ScoreService {
public:
    virtual ~ScoreService() = default;
    // What the service is called on a board's page: "this machine".
    [[nodiscard]] virtual const char* name() const = 0;
    // Takes a run as it ended.
    virtual bool submit(const RunRecord& run, std::string& error) = 0;
    // A board's ranked runs as the service knows them, best first.
    [[nodiscard]] virtual std::vector<RunRecord> table(const BoardId& board, Showing showing, int rows) const = 0;
};

// The run log on this machine: a run is written to it at once.
class LocalScores final : public ScoreService {
public:
    // `path` empty keeps runs in memory only, as for a screenshot.
    LocalScores(RunLog& log, std::string path) : log_(log), path_(std::move(path)) {}
    [[nodiscard]] const char* name() const override { return "this machine"; }
    bool submit(const RunRecord& run, std::string& error) override { return log_.add(run, path_, error); }
    [[nodiscard]] std::vector<RunRecord> table(const BoardId& board, Showing showing, int rows) const override;

private:
    RunLog& log_;
    std::string path_;
};

}  // namespace keyumi::client
