// The out-of-line members of Command (commands.h): the only file that generates the code of the whole variant (BS.1).

#include "pq/document/commands.h"

namespace pq::doc {

Command::Command() = default;
Command::Command(const Command&) = default;
Command::Command(Command&&) noexcept = default;
Command& Command::operator=(const Command&) = default;
Command& Command::operator=(Command&&) noexcept = default;
Command::~Command() = default;

template <class T>
  requires kIsAlternative<T, CommandVariant>
Command::Command(T c) : v(std::in_place_type<T>, std::move(c)) {}

#define PQ_DOC_INSTANTIATE(T) template Command::Command(T);
PQ_DOC_COMMANDS(PQ_DOC_INSTANTIATE)
PQ_DOC_INSTANTIATE(Batch)
#undef PQ_DOC_INSTANTIATE

}  // namespace pq::doc
