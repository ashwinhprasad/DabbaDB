# conanfile.py
from conan import ConanFile

class DabbaDBConan(ConanFile):
    name = "dabbadb"
    version = "0.1"
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeToolchain", "CMakeDeps"

    def requirements(self):
        self.requires("gtest/1.15.0")