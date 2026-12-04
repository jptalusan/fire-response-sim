#include <vector>
#include <string>
#include "objects/firestation.h"
#include "objects/incident.h"
#include "objects/vehicle.h"
#include "objects/hospital.h"
#include "simulator/event.h"

namespace loader {
std::pair<std::vector<FireStation>, std::vector<Vehicle>> loadStationsFromCSV();
std::vector<Incident> loadIncidentsFromCSV();
std::vector<Hospital> loadHospitalsFromCSV(const std::string& path = "");

EventQueue generateEvents(const std::vector<Incident>& incidents);
// Appends the terminal incident that ends the run: a copy of the latest incident one day later, with
// id max(id)+1, incidentIndex incidents.size() and isTerminal set. Throws std::logic_error on an empty vector.
void appendTerminalIncident(std::vector<Incident>& incidents);
void preComputingMatrices(std::vector<FireStation>& stations, 
                          std::vector<Incident>& incidents,
                          std::vector<Vehicle>& apparatuses);
}