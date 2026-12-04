# Instructions for AI agents

## Commits

- The author of every commit is `tigercosmos`. The repository's git
  configuration already has the name and the email address: do not override
  them.
- Do not add an AI co-author or any other AI attribution to a commit message
  or a pull request: no `Co-Authored-By` trailer and no "Generated with" line.

## Tests

Run the tests from `build/src`, because they read their data from relative
paths:

```sh
cmake --build build -j
cd build/src && ./McBopomofoTest && ./McBopomofoEngineTest
```
