#include "turismo/car_loader.h"
#include "turismo/course_loader.h"
#include "turismo/disc_reader.h"
#include "../core/disc/disc_internal.hpp"

#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

const char* regionName(turismo::RegionCode r) {
    switch (r) {
        case turismo::RegionCode::Japan: return "Japan (SCPS-10045)";
        case turismo::RegionCode::Usa: return "USA (SCUS-94194)";
        case turismo::RegionCode::Europe: return "Europe (SCES-00984)";
        default: return "Unknown";
    }
}

void printAabb(const char* label, const turismo::Aabb& box) {
    std::cout << "  " << label << ": min=("
              << std::fixed << std::setprecision(3)
              << box.min.x << ", " << box.min.y << ", " << box.min.z << ") max=("
              << box.max.x << ", " << box.max.y << ", " << box.max.z << ") size=("
              << box.size().x << ", " << box.size().y << ", " << box.size().z << ")\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string discPath;
    uint16_t carId = 1;
    uint16_t courseId = 0;
    std::string outDir;
    bool doExport = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--disc" || arg == "-d") && i + 1 < argc) {
            discPath = argv[++i];
        } else if ((arg == "--car" || arg == "-c") && i + 1 < argc) {
            carId = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if ((arg == "--course" || arg == "-t") && i + 1 < argc) {
            courseId = static_cast<uint16_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if ((arg == "--out-dir" || arg == "--export-dir" || arg == "-o") && i + 1 < argc) {
            outDir = argv[++i];
            doExport = true;
        } else if (arg == "--export" || arg == "-e") {
            doExport = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: turismo_inspect [--disc <bin>] [--car <id>] [--course <id>] [--export] [--out-dir <dir>]\n";
            return 0;
        } else if (discPath.empty()) {
            discPath = arg;
        }
    }

    if (discPath.empty()) {
        discPath = turismo::locateDiscImage();
    }
    if (discPath.empty()) {
        std::cerr << "Error: Could not locate Gran Turismo .bin image. Pass --disc <path>.\n";
        return 1;
    }

    turismo::DiscReader disc;
    if (!disc.open(discPath)) {
        std::cerr << "Error: Failed to open ISO 9660 MODE2/2352 image: " << discPath << "\n";
        return 1;
    }

    std::cout << "=== TurismoVR Retail Disc Inspector ===\n";
    std::cout << "Path:      " << disc.path() << "\n";
    std::cout << "Volume ID: " << disc.volumeId() << "\n";
    std::cout << "Region:    " << regionName(disc.region()) << "\n";
    std::cout << "Files (" << disc.files().size() << "):\n";
    for (const auto& f : disc.files()) {
        std::cout << "  " << std::left << std::setw(20) << f.name
                  << " LBA=" << std::right << std::setw(6) << f.lba
                  << " Size=" << std::setw(10) << f.size << "\n";
    }

    turismo::RgbaTexture bootSplash;
    if (disc.extractBootSplash(bootSplash)) {
        std::cout << "BootSplash: " << bootSplash.width << "x" << bootSplash.height
                  << " RGBA (" << bootSplash.rgba.size() << " bytes)\n";
    } else {
        std::cout << "BootSplash: unavailable\n";
    }

    // Verify SYSTEM.DAT + MUSIC.DAT + STREAM.DAT raw sector access
    turismo::disc_internal::SystemDat sys;
    if (turismo::disc_internal::loadSystemDat(disc, sys)) {
        std::cout << "\n=== SYSTEM.DAT Summary ===\n";
        std::cout << "Courses: " << sys.courses.size()
                  << ", CarCodes: " << sys.cars.size()
                  << ", MusicTracks: " << sys.musicTracks.size()
                  << ", StreamClips: " << sys.streamClips.size() << "\n";

        std::vector<uint8_t> rawMusicSectors;
        if (!sys.musicTracks.empty() &&
            turismo::disc_internal::readMusicTrackRawSectors(disc, 0, 4, rawMusicSectors)) {
            std::cout << "MUSIC.DAT track[0] '" << sys.musicTracks[0].title
                      << "' start=" << sys.musicTracks[0].startSector
                      << " sectors=" << sys.musicTracks[0].sectorCount
                      << " (read " << rawMusicSectors.size() << " raw bytes OK)\n";
        }
        const auto streamEntry = disc.findFile("STREAM.DAT");
        if (streamEntry.has_value() && !sys.streamClips.empty()) {
            uint8_t sec2352[turismo::kRawSectorBytes]{};
            const bool ok = disc.readRawSector2352(
                streamEntry->lba + sys.streamClips[0].startSector, sec2352);
            std::cout << "STREAM.DAT clip[0] start=" << sys.streamClips[0].startSector
                      << " sectors=" << sys.streamClips[0].sectorCount
                      << " (raw sector read " << (ok ? "OK" : "FAIL") << ")\n";
        }
    }

    // Enumerate & load sample car
    turismo::CarLoader carLoader;
    std::vector<turismo::CarSpecInfo> cars;
    if (!carLoader.enumerateCars(disc, cars)) {
        std::cerr << "Error: enumerateCars failed\n";
        return 1;
    }
    std::cout << "\n=== CAR.DAT (" << cars.size() << " cars) ===\n";
    for (size_t i = 0; i < std::min<size_t>(10, cars.size()); ++i) {
        const auto& c = cars[i];
        std::cout << "  [" << std::setw(3) << c.id << "] "
                  << std::left << std::setw(8) << c.code << " "
                  << std::setw(24) << c.name << " "
                  << std::setw(12) << c.maker
                  << " hp=" << std::right << std::setw(4) << c.powerHp
                  << " mass=" << std::setw(4) << c.massKg << "kg\n";
    }

    if (carId >= cars.size()) {
        carId = 1;
    }
    turismo::CarModel car;
    if (!carLoader.loadCar(disc, carId, 0, car, false)) {
        std::cerr << "Error: loadCar(" << carId << ") failed\n";
        return 1;
    }
    size_t carTris = 0, carVerts = 0;
    for (const auto& sm : car.bodyLods[0].submeshes) {
        carVerts += sm.vertices.size();
        carTris += sm.indices.size() / 3;
    }
    std::cout << "\nLoaded Car [" << car.carId << "] " << car.spec.name
              << " (" << car.spec.maker << ", " << car.spec.code << ")\n";
    std::cout << "  LODs=" << car.bodyLods.size()
              << " LOD0_verts=" << carVerts << " LOD0_tris=" << carTris
              << " textures=" << car.textures.size()
              << " paintColors=" << static_cast<int>(car.spec.numColors) << "\n";
    std::cout << "  WheelRadii=(" << car.wheelRadii[0] << ", " << car.wheelRadii[2]
              << ")m WheelOffsets[FL]=(" << car.wheelOffsets[0].x << ", "
              << car.wheelOffsets[0].y << ", " << car.wheelOffsets[0].z << ")\n";
    printAabb("bodyBounds ", car.bodyBounds);
    printAabb("hoodBounds ", car.hoodBounds);
    printAabb("cabinBounds", car.cabinBounds);
    std::cout << "  driverEyeLocal=(" << car.driverEyeLocal.x << ", "
              << car.driverEyeLocal.y << ", " << car.driverEyeLocal.z << ")\n";

    // Enumerate & load sample course
    turismo::CourseLoader courseLoader;
    std::vector<turismo::CourseSummary> courses;
    if (!courseLoader.enumerateCourses(disc, courses)) {
        std::cerr << "Error: enumerateCourses failed\n";
        return 1;
    }
    std::cout << "\n=== COURSE.DAT (" << courses.size() << " courses) ===\n";
    for (size_t i = 0; i < std::min<size_t>(12, courses.size()); ++i) {
        const auto& cs = courses[i];
        std::cout << "  [" << std::setw(2) << cs.id << "] "
                  << std::left << std::setw(32) << cs.name
                  << " len=" << std::right << std::setw(7) << std::fixed << std::setprecision(1) << cs.lengthMeters << "m"
                  << " sectors=" << std::setw(3) << cs.sectorCount << "\n";
    }

    if (courseId >= courses.size()) {
        courseId = 0;
    }
    turismo::CourseModel course;
    if (!courseLoader.loadCourse(disc, courseId, course)) {
        std::cerr << "Error: loadCourse(" << courseId << ") failed\n";
        return 1;
    }
    size_t courseVerts = 0, courseTris = 0;
    for (const auto& blk : course.blocks) {
        for (const auto& sm : blk.submeshes) {
            courseVerts += sm.vertices.size();
            courseTris += sm.indices.size() / 3;
        }
    }
    std::cout << "\nLoaded Course [" << course.summary.id << "] " << course.summary.name << "\n";
    std::cout << "  Length=" << std::fixed << std::setprecision(2) << course.lapLengthMeters
              << "m Sectors=" << course.sectors.size()
              << " Blocks=" << course.blocks.size()
              << " RenderVerts=" << courseVerts
              << " RenderTris=" << courseTris << "\n";
    std::cout << "  CollisionTris=" << course.collisionTris.size()
              << " Walls=" << course.walls.size()
              << " Objects=" << course.objects.size()
              << " Flares=" << course.flares.size()
              << " Textures=" << course.textures.size() << "\n";
    std::cout << "  RacingLines=" << course.racingLines.size();
    if (!course.racingLines.empty()) {
        std::cout << " (line[0] waypoints=" << course.racingLines[0].size() << ")";
    }
    std::cout << " SkyboxTextures=" << course.skybox.textures.size()
              << " SkyDomeMeshes=" << course.skybox.domeSubmeshes.size() << "\n";
    const turismo::Vec3 gridFwd = course.gridPoses[0].orientation.rotate({0.0f, 0.0f, -1.0f});
    std::cout << "  Grid[0]=(" << course.gridPoses[0].position.x << ", "
              << course.gridPoses[0].position.y << ", " << course.gridPoses[0].position.z
              << ") fwd=(" << gridFwd.x << ", " << gridFwd.y << ", " << gridFwd.z << ")\n";
    for (size_t li = 0; li < std::min<size_t>(3, course.racingLines.size()); ++li) {
        const auto& line = course.racingLines[li];
        if (line.empty()) continue;
        const auto& wp0 = line.front();
        const auto& wpLast = line.back();
        int nonMono = 0;
        for (size_t k = 1; k < line.size(); ++k) {
            if (line[k].distanceMeters + 1e-3f < line[k - 1].distanceMeters) {
                ++nonMono;
            }
        }
        std::cout << "  Line[" << li << "] wp[0]=(" << wp0.pos.x << ", " << wp0.pos.y << ", " << wp0.pos.z
                  << ") dist=" << wp0.distanceMeters << ".." << wpLast.distanceMeters
                  << " dotGridFwd=" << wp0.tangent.dot(gridFwd)
                  << " nonMono=" << nonMono << "\n";
    }

    if (doExport) {
        if (outDir.empty()) {
            outDir = ".";
        }
        std::filesystem::create_directories(outDir);
        const std::string carObj = (std::filesystem::path(outDir) / ("car_" + std::to_string(carId) + ".obj")).string();
        const std::string carPpm = (std::filesystem::path(outDir) / ("car_" + std::to_string(carId) + ".ppm")).string();
        const std::string crsObj = (std::filesystem::path(outDir) / ("course_" + std::to_string(courseId) + ".obj")).string();
        const std::string crsPpm = (std::filesystem::path(outDir) / ("course_" + std::to_string(courseId) + ".ppm")).string();

        const bool okCar = turismo::CarLoader::exportObj(car, carObj, carPpm);
        const bool okCrs = turismo::CourseLoader::exportObj(course, crsObj, crsPpm);
        const std::string splashPpm = (std::filesystem::path(outDir) / "boot_splash.ppm").string();
        const bool okSplash = bootSplash.valid() && turismo::disc_internal::writeRgbaAsPpm(bootSplash, splashPpm);
        std::cout << "\nExported:\n"
                  << "  Car OBJ/PPM:    " << (okCar ? "OK" : "FAIL") << " -> " << carObj << " / " << carPpm << "\n"
                  << "  Course OBJ/PPM: " << (okCrs ? "OK" : "FAIL") << " -> " << crsObj << " / " << crsPpm << "\n"
                  << "  BootSplash PPM: " << (okSplash ? "OK" : "FAIL") << " -> " << splashPpm << "\n";
        if (!okCar || !okCrs) {
            return 1;
        }
    }

    return 0;
}
