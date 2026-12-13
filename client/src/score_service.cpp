#include "score_service.hpp"

namespace keyumi::client {

std::vector<RunRecord> LocalScores::table(const BoardId& board, Showing showing, int rows) const {
    std::vector<RunRecord> copies;
    for (const RunRecord* run : log_.table(board, showing, rows)) copies.push_back(*run);
    return copies;
}

}  // namespace keyumi::client
