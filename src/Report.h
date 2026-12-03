#pragma once

#include <map>
#include <string>

// results[functionName] = time complexity text, e.g. "O(n)"
using FunctionResults = std::map<std::string, std::string>;

// results[fileName][functionName] = time complexity text, e.g. "O(n)"
using ComplexityResults = std::map<std::string, FunctionResults>;

// Prints the Time Complexity Calculator report for every file and function.
void printReport(const ComplexityResults &results);
